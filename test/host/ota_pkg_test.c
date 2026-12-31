/*
 * Standalone host regression test suite for BTGW-OTA v1:
 *   - src/ota/ota_pkg.c (streaming .ota.tar ingestion engine)
 *   - src/ota/ota_tbyb.c (persistent state, crash recovery, cooperative TBYB + post-confirm)
 *   - src/ota/delta.c (real BTGD v1 binary delta decoder)
 *   - src/fs/fs_untar.c (real streaming POSIX ustar parser)
 *   - src/crypto/sha256.c (real FIPS 180-4 SHA-256)
 *
 * Build & run:
 *   gcc -O1 -Wall -Wextra -Werror -DCONFIG_PEX_ALLOW_UNSIGNED=1 -Isrc \
 *       test/host/ota_pkg_test.c src/ota/ota_pkg.c src/ota/ota_tbyb.c \
 *       src/ota/delta.c src/fs/fs_untar.c src/crypto/sha256.c \
 *       -o /tmp/ota_pkg_test && /tmp/ota_pkg_test
 */
#include "ota/ota_pkg.h"
#include "ota/ota_tbyb.h"
#include "ota/delta.h"
#include "crypto/sha256.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fails  = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

/* ============================================================================
 *  Simulated Device Environment (LittleFS + SD + A/B Flash + Probes + Events)
 * ============================================================================ */

#define SIM_MAX_FILES    64
#define SIM_MAX_FILE_SZ  32768
#define SIM_MAX_HANDLES  8
#define SIM_SLOT_SZ      32768
#define SIM_MAX_EVENTS   128

typedef struct {
    bool     used;
    char     path[OTA_PKG_PATH_MAX + 16];
    uint8_t  data[SIM_MAX_FILE_SZ];
    size_t   len;
} sim_file_t;

typedef struct {
    bool     open;
    bool     is_write;
    char     path[OTA_PKG_PATH_MAX + 16];
    int      file_idx;
    size_t   pos;
    uint8_t  wbuf[SIM_MAX_FILE_SZ];
    size_t   wlen;
    uint32_t erased_sector_mask;
} sim_handle_t;

typedef struct {
    char ev[32];
    char json[768];
} sim_event_t;

typedef struct {
    /* LittleFS */
    sim_file_t   files[SIM_MAX_FILES];
    sim_handle_t handles[SIM_MAX_HANDLES];
    uint32_t     lfs_free_bytes;
    uint32_t     total_fs_writes;
    uint32_t     stage_file_creations;

    /* SD card (single .ota.tar slot for test) */
    char         sd_path[OTA_PKG_PATH_MAX];
    uint8_t     *sd_data;
    size_t       sd_len;
    uint32_t     sd_free_bytes;

    /* A/B flash slots */
    uint8_t      slot[2][SIM_SLOT_SZ];
    size_t       slot_len[2];
    int          active_slot;
    int          armed_slot;
    bool         buy_pending;
    bool         bought;
    int          buy_calls;
    int          reboot_calls;
    bool         last_reboot_flash_update;

    /* In-flight FW flash stream */
    bool         fw_open;
    ota_step_enc_t fw_enc;
    uint8_t      fw_stage[SIM_SLOT_SZ];
    size_t       fw_len;
    uint32_t     fw_erased_mask;
    uint32_t     fw_erases_total;
    bool         fw_sector0_written;
    delta_dec_t  fw_delta;
    bool         fw_delta_err;

    /* Cooperative sector accounting (reset per tick!) */
    uint32_t     tick_sector_erases;
    uint32_t     tick_sector_progs;
    uint32_t     max_erases_per_tick;
    uint32_t     btstack_polls;
    uint32_t     btstack_polls_fw;
    uint32_t     btstack_polls_delta;
    uint32_t     btstack_polls_pex;

    /* Mock TBYB network/hardware probes */
    bool         uplink_ready;
    uint16_t     icmp_replies;
    uint16_t     icmp_target_replies;
    bool         icmp_fail;
    bool         ble_ready;
    bool         c6_ready;
    bool         tcp_ready;
    bool         http_ready;
    bool         pipe_ready;
    int          probe_calls;

    /* Mock PEX installer state */
    char         pex_installed_name[32];
    uint8_t      pex_installed_data[SIM_MAX_FILE_SZ];
    size_t       pex_installed_len;
    size_t       pex_off;
    bool         pex_started;
    bool         pex_autostart;
    uint32_t     pex_ticks;
    bool         coproc_flasher_launched;

    /* Mock cooperative pre-confirm RF co-processor flasher / rollback state */
    bool                coproc_wire_hooks;
    int                 coproc_flash_starts;
    bool                coproc_last_hold_confirm;
    ota_coproc_target_t coproc_last_target;
    int                 coproc_confirm_calls;
    int                 coproc_rollback_starts;
    int                 coproc_poll_calls;
    int                 coproc_flash_ticks_needed;
    int                 coproc_rb_ticks_needed;
    int                 coproc_ticks_elapsed;
    bool                coproc_in_rollback;
    ota_coproc_status_t coproc_flash_outcome; /* VERIFIED, ROLLED_BACK, FAILED */
    ota_coproc_status_t coproc_rb_outcome;    /* ROLLED_BACK, IDLE, FAILED */
    char                coproc_err[48];

    /* Pipe event capture */
    sim_event_t  events[SIM_MAX_EVENTS];
    int          event_count;
} sim_dev_t;

static void sim_init(sim_dev_t *d) {
    memset(d, 0, sizeof *d);
    d->lfs_free_bytes = 512u * 1024u;
    d->sd_free_bytes  = 16u * 1024u * 1024u;
    d->active_slot    = 0;
    d->armed_slot     = -1;
}

static void sim_tick_reset(sim_dev_t *d) {
    d->tick_sector_erases = 0;
    d->tick_sector_progs  = 0;
}

static void sim_record_tick_max(sim_dev_t *d) {
    if (d->tick_sector_erases > d->max_erases_per_tick) {
        d->max_erases_per_tick = d->tick_sector_erases;
    }
}

static void sim_btstack_poll(sim_dev_t *d, int bucket) {
    d->btstack_polls++;
    if (bucket == 1) d->btstack_polls_fw++;
    else if (bucket == 2) d->btstack_polls_delta++;
    else if (bucket == 3) d->btstack_polls_pex++;
}

static int sim_find_file(sim_dev_t *d, const char *path) {
    for (int i = 0; i < SIM_MAX_FILES; i++) {
        if (d->files[i].used && strcmp(d->files[i].path, path) == 0) return i;
    }
    return -1;
}

static int sim_put_file(sim_dev_t *d, const char *path, const void *data, size_t len) {
    if (len > SIM_MAX_FILE_SZ) return -1;
    int idx = sim_find_file(d, path);
    if (idx < 0) {
        for (int i = 0; i < SIM_MAX_FILES; i++) {
            if (!d->files[i].used) { idx = i; break; }
        }
    }
    if (idx < 0) return -1;
    d->files[idx].used = true;
    snprintf(d->files[idx].path, sizeof d->files[idx].path, "%s", path);
    if (len > 0) memcpy(d->files[idx].data, data, len);
    d->files[idx].len = len;
    return 0;
}

static bool sim_file_eq_str(sim_dev_t *d, const char *path, const char *expected) {
    int idx = sim_find_file(d, path);
    if (idx < 0) return false;
    size_t elen = strlen(expected);
    return d->files[idx].len == elen && memcmp(d->files[idx].data, expected, elen) == 0;
}

static bool sim_file_eq_buf(sim_dev_t *d, const char *path, const uint8_t *buf, size_t len) {
    int idx = sim_find_file(d, path);
    if (idx < 0) return false;
    return d->files[idx].len == len && memcmp(d->files[idx].data, buf, len) == 0;
}

static bool sim_file_exists(sim_dev_t *d, const char *path) {
    return sim_find_file(d, path) >= 0;
}

static int sim_count_prefix(sim_dev_t *d, const char *prefix) {
    size_t plen = strlen(prefix);
    int cnt = 0;
    for (int i = 0; i < SIM_MAX_FILES; i++) {
        if (d->files[i].used && strncmp(d->files[i].path, prefix, plen) == 0) cnt++;
    }
    return cnt;
}

/* ---------- Synthetic ECDSA P-256 mock ---------- */

static void mock_ecdsa_sign(const uint8_t hash32[32], uint8_t sig64[64]) {
    for (int i = 0; i < 64; i++) {
        sig64[i] = (uint8_t)(hash32[i % 32] ^ 0xA5u ^ (uint8_t)i);
    }
}

static bool cb_ecdsa_verify(void *ctx, const uint8_t hash32[32], const uint8_t sig64[64]) {
    (void)ctx;
    uint8_t want[64];
    mock_ecdsa_sign(hash32, want);
    return memcmp(want, sig64, 64) == 0;
}

/* ---------- Vtable FS callbacks ---------- */

static void *cb_fs_open_read(void *ctx, const char *path, size_t *out_size) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int idx = sim_find_file(d, path);
    if (idx < 0) return NULL;
    for (int i = 0; i < SIM_MAX_HANDLES; i++) {
        if (!d->handles[i].open) {
            d->handles[i].open = true;
            d->handles[i].is_write = false;
            d->handles[i].file_idx = idx;
            d->handles[i].pos = 0;
            snprintf(d->handles[i].path, sizeof d->handles[i].path, "%s", path);
            if (out_size) *out_size = d->files[idx].len;
            return &d->handles[i];
        }
    }
    return NULL;
}

static int cb_fs_read(void *ctx, void *handle, uint8_t *buf, size_t len) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    sim_handle_t *h = (sim_handle_t *)handle;
    if (!h || !h->open || h->is_write) return -1;
    sim_file_t *f = &d->files[h->file_idx];
    if (h->pos >= f->len) return 0;
    size_t rem = f->len - h->pos;
    size_t take = len < rem ? len : rem;
    memcpy(buf, f->data + h->pos, take);
    h->pos += take;
    return (int)take;
}

static int cb_fs_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int idx = sim_find_file(d, path);
    if (idx < 0) return -1;
    sim_file_t *f = &d->files[idx];
    if (off > f->len) return -1;
    size_t rem = f->len - off;
    size_t take = len < rem ? len : rem;
    if (take > 0) memcpy(buf, f->data + off, take);
    return (int)take;
}

static void *cb_fs_open_write(void *ctx, const char *path) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->total_fs_writes++;
    if (strncmp(path, "ota/stage/", 10) == 0 ||
        strcmp(path, "ota/manifest.json.tmp") == 0 ||
        strcmp(path, "ota/manifest.json") == 0) {
        d->stage_file_creations++;
    }
    for (int i = 0; i < SIM_MAX_HANDLES; i++) {
        if (!d->handles[i].open) {
            memset(&d->handles[i], 0, sizeof d->handles[i]);
            d->handles[i].open = true;
            d->handles[i].is_write = true;
            snprintf(d->handles[i].path, sizeof d->handles[i].path, "%s", path);
            return &d->handles[i];
        }
    }
    return NULL;
}

static int cb_fs_write(void *ctx, void *handle, const uint8_t *data, size_t len) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    sim_handle_t *h = (sim_handle_t *)handle;
    if (!h || !h->open || !h->is_write) return -1;
    if (h->wlen + len > SIM_MAX_FILE_SZ) return -1;
    d->total_fs_writes++;

    /* Track simulated 4 KB flash sector erases/programs for this write */
    if (len > 0) {
        uint32_t s0 = (uint32_t)(h->wlen / OTA_PKG_SECTOR_SIZE);
        uint32_t s1 = (uint32_t)((h->wlen + len - 1u) / OTA_PKG_SECTOR_SIZE);
        for (uint32_t s = s0; s <= s1 && s < 32u; s++) {
            if ((h->erased_sector_mask & (1u << s)) == 0) {
                h->erased_sector_mask |= (1u << s);
                d->tick_sector_erases++;
            }
            d->tick_sector_progs++;
        }
        memcpy(h->wbuf + h->wlen, data, len);
        h->wlen += len;
    }
    return 0;
}

static int cb_fs_close(void *ctx, void *handle, bool abort_write) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    sim_handle_t *h = (sim_handle_t *)handle;
    if (!h || !h->open) return -1;
    int rc = 0;
    if (h->is_write && !abort_write) {
        rc = sim_put_file(d, h->path, h->wbuf, h->wlen);
    }
    h->open = false;
    return rc;
}

static int cb_fs_replace(void *ctx, const char *src, const char *dst) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int sidx = sim_find_file(d, src);
    if (sidx < 0) return -1;
    int didx = sim_find_file(d, dst);
    if (didx >= 0 && didx != sidx) {
        d->files[didx].used = false;
    }
    snprintf(d->files[sidx].path, sizeof d->files[sidx].path, "%s", dst);
    d->total_fs_writes++;
    return 0;
}

static int cb_fs_remove(void *ctx, const char *path) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int idx = sim_find_file(d, path);
    if (idx < 0) return -1;
    d->files[idx].used = false;
    return 0;
}

static int cb_fs_mkdir(void *ctx, const char *path) {
    (void)ctx; (void)path;
    return 0;
}

static int cb_fs_stat(void *ctx, const char *path, size_t *out_size) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int idx = sim_find_file(d, path);
    if (idx < 0) return -1;
    if (out_size) *out_size = d->files[idx].len;
    return 0;
}

static uint32_t cb_fs_free_bytes(void *ctx) {
    return ((sim_dev_t *)ctx)->lfs_free_bytes;
}

static int cb_fs_remove_tree(void *ctx, const char *prefix) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    size_t plen = strlen(prefix);
    for (int i = 0; i < SIM_MAX_FILES; i++) {
        if (!d->files[i].used) continue;
        if (strncmp(d->files[i].path, prefix, plen) == 0 &&
            (d->files[i].path[plen] == '/' || d->files[i].path[plen] == '\0')) {
            d->files[i].used = false;
        }
    }
    return 0;
}

static int cb_sd_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    if (!d->sd_data || strcmp(path, d->sd_path) != 0) return -1;
    if (off > d->sd_len) return -1;
    size_t rem = d->sd_len - off;
    size_t take = len < rem ? len : rem;
    if (take > 0) memcpy(buf, d->sd_data + off, take);
    return (int)take;
}

static uint32_t cb_sd_free_bytes(void *ctx) {
    return ((sim_dev_t *)ctx)->sd_free_bytes;
}

/* ---------- Simulated A/B Flash Slot callbacks ---------- */

static int sim_fw_delta_hdr(void *ctx, const btgd_hdr_t *hdr) {
    (void)ctx;
    if (hdr->new_len > SIM_SLOT_SZ) return DELTA_ERR_SIZE;
    return DELTA_OK;
}

static int sim_fw_delta_read_base(void *ctx, uint32_t off, uint8_t *dst, size_t n) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int a = d->active_slot;
    if (off + n > d->slot_len[a]) return -1;
    memcpy(dst, d->slot[a] + off, n);
    return 0;
}

static void sim_fw_record_sectors(sim_dev_t *d, size_t off, size_t len) {
    if (len == 0) return;
    uint32_t s0 = (uint32_t)(off / OTA_PKG_SECTOR_SIZE);
    uint32_t s1 = (uint32_t)((off + len - 1u) / OTA_PKG_SECTOR_SIZE);
    for (uint32_t s = s0; s <= s1 && s < 32u; s++) {
        if ((d->fw_erased_mask & (1u << s)) == 0) {
            d->fw_erased_mask |= (1u << s);
            d->tick_sector_erases++;
            d->fw_erases_total++;
        }
        d->tick_sector_progs++;
    }
}

static int sim_fw_delta_write(void *ctx, const uint8_t *src, size_t n) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    if (d->fw_len + n > SIM_SLOT_SZ) return -1;
    sim_fw_record_sectors(d, d->fw_len, n);
    memcpy(d->fw_stage + d->fw_len, src, n);
    d->fw_len += n;
    return 0;
}

static int cb_fw_begin(void *ctx, uint32_t payload_size, ota_step_enc_t enc,
                       const uint8_t *base_sha256, const uint8_t *target_sha256,
                       uint32_t target_size) {
    (void)payload_size; (void)base_sha256; (void)target_sha256; (void)target_size;
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->fw_open = true;
    d->fw_enc = enc;
    d->fw_len = 0;
    d->fw_erased_mask = 0;
    d->fw_sector0_written = false;
    d->fw_delta_err = false;
    if (enc == OTA_ENC_BTGD) {
        delta_init(&d->fw_delta, sim_fw_delta_hdr, sim_fw_delta_read_base, sim_fw_delta_write, d);
    }
    return 0;
}

static int cb_fw_write(void *ctx, const uint8_t *data, size_t len) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    if (!d->fw_open) return -1;
    if (d->fw_enc == OTA_ENC_BTGD) {
        int rc = delta_feed(&d->fw_delta, data, len);
        if (rc != DELTA_OK) { d->fw_delta_err = true; return -1; }
        return 0;
    }
    if (d->fw_len + len > SIM_SLOT_SZ) return -1;
    /* Sector 0 (0..4095) is held in RAM until fw_finish(); sectors >= 1 erase/program now */
    size_t start = d->fw_len;
    size_t end   = d->fw_len + len;
    if (end > OTA_PKG_SECTOR_SIZE) {
        size_t s = start > OTA_PKG_SECTOR_SIZE ? start : OTA_PKG_SECTOR_SIZE;
        sim_fw_record_sectors(d, s, end - s);
    }
    memcpy(d->fw_stage + d->fw_len, data, len);
    d->fw_len += len;
    return 0;
}

static int cb_fw_finish(void *ctx, uint8_t out_hash[32]) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    if (!d->fw_open) return -1;
    d->fw_open = false;

    uint8_t digest[32];
    size_t img_len = 0;
    if (d->fw_enc == OTA_ENC_BTGD) {
        if (d->fw_delta_err || delta_finish(&d->fw_delta) != DELTA_OK) return -1;
        if (!(d->fw_delta.hdr.flags & BTGD_F_HAS_SIG)) return -1;
        sha256(d->fw_stage, d->fw_len, digest);
        if (!cb_ecdsa_verify(d, digest, d->fw_delta.hdr.sig)) return -1;
        img_len = d->fw_len;
    } else {
        if (d->fw_len <= 64u) return -1;
        img_len = d->fw_len - 64u;
        sha256(d->fw_stage, img_len, digest);
        if (!cb_ecdsa_verify(d, digest, d->fw_stage + img_len)) return -1;
    }

    /* Program sector 0 into inactive slot now that inner FW signature passed! */
    int target = 1 - d->active_slot;
    memcpy(d->slot[target], d->fw_stage, img_len);
    d->slot_len[target] = img_len;
    d->fw_sector0_written = true;
    d->armed_slot = target;
    memcpy(out_hash, digest, 32);
    return 0;
}

static void cb_fw_abort(void *ctx) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->fw_open = false;
    d->fw_len = 0;
    d->fw_sector0_written = false;
}

static int cb_running_fw_sha256(void *ctx, uint8_t out[32]) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    int a = d->active_slot;
    if (d->slot_len[a] == 0) return -1;
    sha256(d->slot[a], d->slot_len[a], out);
    return 0;
}

/* ---------- Simulated TBYB boot ROM, probes, PEX & events ---------- */

static bool cb_buy_pending(void *ctx) { return ((sim_dev_t *)ctx)->buy_pending; }

static int cb_buy(void *ctx) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->buy_calls++;
    d->buy_pending = false;
    d->bought = true;
    return 0;
}

static int cb_slot_active(void *ctx) { return ((sim_dev_t *)ctx)->active_slot; }

static void cb_reboot(void *ctx, bool flash_update_other) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->reboot_calls++;
    d->last_reboot_flash_update = flash_update_other;
    if (flash_update_other && d->armed_slot >= 0) {
        d->active_slot = d->armed_slot;
        d->buy_pending = true;
    } else if (!flash_update_other && d->buy_pending) {
        /* Boot ROM reverts to previous slot */
        d->active_slot = 1 - d->active_slot;
        d->buy_pending = false;
    }
}

static ota_gate_state_t cb_probe_uplink(void *ctx, const char *iface) {
    (void)iface;
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    return d->uplink_ready ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static ota_gate_state_t cb_probe_icmp(void *ctx, const char *host, uint16_t count,
                                      uint16_t interval_ms, uint32_t now_ms, uint16_t *out_ok) {
    (void)host; (void)interval_ms; (void)now_ms;
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    if (d->icmp_fail) return OTA_GATE_FAIL;
    if (d->icmp_replies < d->icmp_target_replies) {
        d->icmp_replies++;
    }
    if (out_ok) *out_ok = d->icmp_replies;
    return (d->icmp_replies >= count) ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static ota_gate_state_t cb_probe_tcp(void *ctx, const char *host, uint16_t port, uint32_t now_ms) {
    (void)host; (void)port; (void)now_ms;
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    return d->tcp_ready ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static ota_gate_state_t cb_probe_http(void *ctx, const char *url, uint16_t expect_status, uint32_t now_ms) {
    (void)url; (void)expect_status; (void)now_ms;
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    return d->http_ready ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static ota_gate_state_t cb_probe_ble(void *ctx) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    return d->ble_ready ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static ota_gate_state_t cb_probe_c6(void *ctx) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    return d->c6_ready ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static ota_gate_state_t cb_probe_pipe(void *ctx, const char *transport) {
    (void)transport;
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->probe_calls++;
    return d->pipe_ready ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

static int cb_pex_install_step(void *ctx, const char *name, const char *src_path,
                               bool is_sd, uint32_t tar_off, uint32_t size,
                               bool start_after, bool autostart,
                               bool *done_out, uint32_t *bytes_done_out) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    if (size > SIM_MAX_FILE_SZ) return -1;
    if (d->pex_off == 0) {
        snprintf(d->pex_installed_name, sizeof d->pex_installed_name, "%s", name);
        d->pex_installed_len = size;
    }
    /* Exactly 1 flash sector (<= 4096 B) per cooperative tick! */
    size_t rem = size - d->pex_off;
    size_t chunk = rem > OTA_PKG_SECTOR_SIZE ? OTA_PKG_SECTOR_SIZE : rem;
    if (chunk > 0) {
        int r = is_sd
                    ? cb_sd_read_at(d, src_path, tar_off + (uint32_t)d->pex_off,
                                    d->pex_installed_data + d->pex_off, chunk)
                    : cb_fs_read_at(d, src_path, (uint32_t)d->pex_off,
                                    d->pex_installed_data + d->pex_off, chunk);
        if (r != (int)chunk) return -1;
        d->pex_off += chunk;
        d->tick_sector_erases++;
        d->tick_sector_progs++;
    }
    d->pex_ticks++;
    if (bytes_done_out) *bytes_done_out = (uint32_t)d->pex_off;
    if (d->pex_off >= size) {
        *done_out = true;
        d->pex_started = start_after;
        d->pex_autostart = autostart;
        d->pex_off = 0;
    } else {
        *done_out = false;
    }
    return 0;
}

static void cb_launch_coproc(void *ctx) {
    ((sim_dev_t *)ctx)->coproc_flasher_launched = true;
}

static int cb_coproc_flash_start(void *ctx, ota_coproc_target_t target, bool hold_confirm) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->coproc_flash_starts++;
    d->coproc_last_target = target;
    d->coproc_last_hold_confirm = hold_confirm;
    d->coproc_in_rollback = false;
    d->coproc_ticks_elapsed = 0;
    return 0;
}

static ota_coproc_status_t cb_coproc_poll(void *ctx, ota_coproc_target_t target,
                                          uint8_t *pct_out, char *err_out, size_t err_cap) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->coproc_poll_calls++;
    d->coproc_last_target = target;
    d->coproc_ticks_elapsed++;
    int need = d->coproc_in_rollback ? d->coproc_rb_ticks_needed : d->coproc_flash_ticks_needed;
    if (need <= 0) need = 1;
    if (d->coproc_ticks_elapsed < need) {
        if (pct_out) *pct_out = (uint8_t)((d->coproc_ticks_elapsed * 100) / need);
        return OTA_COPROC_RUNNING;
    }
    if (pct_out) *pct_out = 100u;
    if (err_out && err_cap > 0 && d->coproc_err[0]) {
        snprintf(err_out, err_cap, "%s", d->coproc_err);
    }
    return d->coproc_in_rollback ? d->coproc_rb_outcome : d->coproc_flash_outcome;
}

static int cb_coproc_confirm(void *ctx, ota_coproc_target_t target) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->coproc_confirm_calls++;
    d->coproc_last_target = target;
    return 0;
}

static int cb_coproc_rollback_start(void *ctx, ota_coproc_target_t target) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    d->coproc_rollback_starts++;
    d->coproc_last_target = target;
    d->coproc_in_rollback = true;
    d->coproc_ticks_elapsed = 0;
    return 0;
}

static void cb_emit_event(void *ctx, const char *ev_name, const char *json) {
    sim_dev_t *d = (sim_dev_t *)ctx;
    if (d->event_count < SIM_MAX_EVENTS) {
        snprintf(d->events[d->event_count].ev, sizeof d->events[0].ev, "%s", ev_name);
        snprintf(d->events[d->event_count].json, sizeof d->events[0].json, "%s", json);
        d->event_count++;
    }
}

static bool sim_has_event(const sim_dev_t *d, const char *ev_name, const char *substr) {
    for (int i = 0; i < d->event_count; i++) {
        if (strcmp(d->events[i].ev, ev_name) == 0 &&
            (!substr || strstr(d->events[i].json, substr) != NULL)) {
            return true;
        }
    }
    return false;
}

static ota_pkg_io_t make_pkg_io(sim_dev_t *d) {
    ota_pkg_io_t io;
    memset(&io, 0, sizeof io);
    io.ctx               = d;
    io.fs_open_read      = cb_fs_open_read;
    io.fs_read           = cb_fs_read;
    io.fs_open_write     = cb_fs_open_write;
    io.fs_write          = cb_fs_write;
    io.fs_close          = cb_fs_close;
    io.fs_replace        = cb_fs_replace;
    io.fs_remove         = cb_fs_remove;
    io.fs_mkdir          = cb_fs_mkdir;
    io.fs_stat           = cb_fs_stat;
    io.fs_free_bytes     = cb_fs_free_bytes;
    io.fs_remove_tree    = cb_fs_remove_tree;
    io.sd_read_at        = cb_sd_read_at;
    io.sd_free_bytes     = cb_sd_free_bytes;
    io.fw_begin          = cb_fw_begin;
    io.fw_write          = cb_fw_write;
    io.fw_finish         = cb_fw_finish;
    io.fw_abort          = cb_fw_abort;
    io.running_fw_sha256 = cb_running_fw_sha256;
    io.ecdsa_verify      = cb_ecdsa_verify;
    io.on_event          = cb_emit_event;
    return io;
}

static ota_tbyb_io_t make_tbyb_io(sim_dev_t *d) {
    ota_tbyb_io_t io;
    memset(&io, 0, sizeof io);
    io.ctx                   = d;
    io.fs_open_read          = cb_fs_open_read;
    io.fs_read               = cb_fs_read;
    io.fs_read_at            = cb_fs_read_at;
    io.fs_open_write         = cb_fs_open_write;
    io.fs_write              = cb_fs_write;
    io.fs_close              = cb_fs_close;
    io.fs_replace            = cb_fs_replace;
    io.fs_remove             = cb_fs_remove;
    io.fs_mkdir              = cb_fs_mkdir;
    io.fs_stat               = cb_fs_stat;
    io.fs_remove_tree        = cb_fs_remove_tree;
    io.sd_read_at            = cb_sd_read_at;
    io.buy_pending           = cb_buy_pending;
    io.buy                   = cb_buy;
    io.slot_active           = cb_slot_active;
    io.reboot                = cb_reboot;
    io.probe_uplink          = cb_probe_uplink;
    io.probe_icmp_ping       = cb_probe_icmp;
    io.probe_tcp_connect     = cb_probe_tcp;
    io.probe_http            = cb_probe_http;
    io.probe_ble_ready       = cb_probe_ble;
    io.probe_c6_ready        = cb_probe_c6;
    io.probe_pipe_client     = cb_probe_pipe;
    io.pex_install_step      = cb_pex_install_step;
    io.launch_coproc_flasher = cb_launch_coproc;
    if (d->coproc_wire_hooks) {
        io.coproc_flash_start    = cb_coproc_flash_start;
        io.coproc_poll           = cb_coproc_poll;
        io.coproc_confirm        = cb_coproc_confirm;
        io.coproc_rollback_start = cb_coproc_rollback_start;
    }
    io.emit_event            = cb_emit_event;
    return io;
}

/* ============================================================================
 *  POSIX ustar & BTGD v1 test builders (host test harness only)
 * ============================================================================ */

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} buf_t;

static void b_push(buf_t *b, const void *src, size_t n) {
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2u : 4096u;
        while (ncap < b->len + n) ncap *= 2u;
        b->buf = (uint8_t *)realloc(b->buf, ncap);
        b->cap = ncap;
    }
    if (n > 0) memcpy(b->buf + b->len, src, n);
    b->len += n;
}

static void b_push_zeros(buf_t *b, size_t n) {
    uint8_t z[512];
    memset(z, 0, sizeof z);
    while (n > 0) {
        size_t take = n < sizeof(z) ? n : sizeof(z);
        b_push(b, z, take);
        n -= take;
    }
}

static void b_u8(buf_t *b, uint8_t v) { b_push(b, &v, 1); }

static void b_u32(buf_t *b, uint32_t v) {
    uint8_t x[4] = {
        (uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu),
        (uint8_t)((v >> 16) & 0xFFu), (uint8_t)((v >> 24) & 0xFFu),
    };
    b_push(b, x, 4);
}

static void b_varint(buf_t *b, uint32_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v) byte |= 0x80u;
        b_u8(b, byte);
    } while (v);
}

static void tar_add_file(buf_t *b, const char *path, const void *data, size_t size) {
    uint8_t hdr[512];
    memset(hdr, 0, sizeof hdr);
    snprintf((char *)hdr, 100, "%s", path);
    snprintf((char *)(hdr + 100), 8, "0000644");
    snprintf((char *)(hdr + 108), 8, "0000000");
    snprintf((char *)(hdr + 116), 8, "0000000");
    snprintf((char *)(hdr + 124), 12, "%011lo", (unsigned long)size);
    snprintf((char *)(hdr + 136), 12, "00000000000");
    memset(hdr + 148, ' ', 8);
    hdr[156] = '0';
    memcpy(hdr + 257, "ustar", 6);
    hdr[263] = '0';
    hdr[264] = '0';

    uint32_t sum = 0;
    for (size_t i = 0; i < 512; i++) sum += hdr[i];
    char csum[16];
    snprintf(csum, sizeof csum, "%06o", (unsigned)(sum & 0x3FFFFu));
    memcpy(hdr + 148, csum, 6);
    hdr[154] = '\0';
    hdr[155] = ' ';

    b_push(b, hdr, 512);
    if (size > 0) b_push(b, data, size);
    size_t pad = (512u - (size % 512u)) % 512u;
    if (pad > 0) b_push_zeros(b, pad);
}

static void tar_finish(buf_t *b) {
    b_push_zeros(b, 1024);
}

/* Real BTGD v1 encoder using COPY, PATCH (RLE-0), and LITERAL opcodes in
 * <= 2048-byte chunks so cooperative streaming stays strictly <= 1 sector/tick. */
static void build_btgd_delta(buf_t *out, const uint8_t *base, size_t base_len,
                             const uint8_t *target, size_t target_len,
                             bool with_sig) {
    uint8_t base_sha[32], new_sha[32];
    sha256(base, base_len, base_sha);
    sha256(target, target_len, new_sha);

    b_push(out, "BTGD", 4);
    b_u8(out, BTGD_VERSION);
    b_u8(out, with_sig ? BTGD_F_HAS_SIG : 0u);
    b_u8(out, 0);
    b_u8(out, 0);
    b_u32(out, (uint32_t)base_len);
    b_push(out, base_sha, 32);
    b_u32(out, (uint32_t)target_len);
    b_push(out, new_sha, 32);

    if (with_sig) {
        uint8_t sig[64];
        mock_ecdsa_sign(new_sha, sig);
        b_push(out, new_sha, 32); /* new_file_sha256 */
        b_push(out, sig, 64);
    }

    /* Emit chunks <= 1024 B: COPY if identical to base, PATCH if same size & mostly same,
     * LITERAL for tail beyond base_len. */
    size_t pos = 0;
    while (pos < target_len) {
        size_t chunk = target_len - pos;
        if (chunk > 1024u) chunk = 1024u;

        if (pos + chunk <= base_len && memcmp(base + pos, target + pos, chunk) == 0) {
            b_u8(out, BTGD_OP_COPY);
            b_varint(out, (uint32_t)pos);
            b_varint(out, (uint32_t)chunk);
        } else if (pos + chunk <= base_len) {
            /* Encode PATCH with RLE-0 */
            buf_t rle = {0};
            size_t i = 0;
            while (i < chunk) {
                uint8_t diff = (uint8_t)(target[pos + i] - base[pos + i]);
                if (diff == 0) {
                    size_t run = 0;
                    while (i + run < chunk && target[pos + i + run] == base[pos + i + run]) run++;
                    b_u8(&rle, 0x00);
                    b_varint(&rle, (uint32_t)run);
                    i += run;
                } else {
                    b_u8(&rle, diff);
                    i++;
                }
            }
            b_u8(out, BTGD_OP_PATCH);
            b_varint(out, (uint32_t)pos);
            b_varint(out, (uint32_t)chunk);
            b_varint(out, (uint32_t)rle.len);
            b_push(out, rle.buf, rle.len);
            free(rle.buf);
        } else {
            b_u8(out, BTGD_OP_LITERAL);
            b_varint(out, (uint32_t)chunk);
            b_push(out, target + pos, chunk);
        }
        pos += chunk;
    }
}

static void sha256_hex(const void *data, size_t len, char out[65]) {
    uint8_t d[32];
    sha256(data, len, d);
    ota_hex_encode(d, 32, out);
}

static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed) {
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)((i * 37u + seed * 13u + (i >> 8)) & 0xFFu);
    }
}

/* Build signed raw firmware image (payload || 64-byte mock ECDSA sig). */
static void build_signed_fw(buf_t *out, size_t body_len, uint8_t seed) {
    uint8_t *body = (uint8_t *)malloc(body_len);
    fill_pattern(body, body_len, seed);
    uint8_t h[32], sig[64];
    sha256(body, body_len, h);
    mock_ecdsa_sign(h, sig);
    b_push(out, body, body_len);
    b_push(out, sig, 64);
    free(body);
}

/* Feed an entire .ota.tar cooperatively (<= 2048 B per tick) while asserting
 * <= 1 flash sector erase per tick and interleaving BTstack polls! */
static int feed_pkg_coop(ota_pkg_t *pkg, sim_dev_t *dev, const uint8_t *tar, size_t len,
                         size_t chunk_sz, bool check_nonstarve) {
    size_t off = 0;
    while (off < len) {
        size_t take = len - off;
        if (take > chunk_sz) take = chunk_sz;
        sim_tick_reset(dev);
        int rc = ota_pkg_feed(pkg, tar + off, take);
        sim_record_tick_max(dev);
        if (check_nonstarve) {
            CHECK(dev->tick_sector_erases <= 1u, "ota_pkg_feed <= 1 flash sector erase per tick");
        }
        sim_btstack_poll(dev, pkg->phase == OTA_PHASE_FLASHING_FW ? 1 : 0);
        if (rc != OTA_PKG_OK) return rc;
        off += take;
    }
    return OTA_PKG_OK;
}

/* ============================================================================
 *  Test 1: Mode B (Zero-Staging Streaming) Full Lifecycle + Cooperative Checks
 * ============================================================================ */
static void test_mode_b_full_lifecycle(void) {
    sim_dev_t dev;
    sim_init(&dev);

    /* Initial device state: Slot 0 active, old configs, old web/app.js.gz, obsolete file */
    fill_pattern(dev.slot[0], 16384, 0x11);
    dev.slot_len[0] = 16384;
    sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"OldNet\"}", 17);
    sim_put_file(&dev, "web/js/obsolete.js.gz", "OLD_OBSOLETE", 12);

    /* Base & target web asset (12 KB = 3 flash sectors) for real BTGD delta */
    uint8_t base_js[12288], new_js[12288];
    fill_pattern(base_js, sizeof base_js, 0x22);
    memcpy(new_js, base_js, sizeof new_js);
    for (size_t i = 200; i < sizeof(new_js); i += 500) {
        new_js[i] ^= 0x5Au;
        new_js[i + 1] ^= 0x33u;
    }
    sim_put_file(&dev, "web/js/app.js.gz", base_js, sizeof base_js);

    buf_t delta_js = {0};
    build_btgd_delta(&delta_js, base_js, sizeof base_js, new_js, sizeof new_js, false);

    /* New files in package */
    const char *new_wifi = "{\"ssid\":\"NewNet\",\"pass\":\"s3cr3t\"}";
    const char *new_wg   = "{\"endpoint\":\"10.0.0.1:51820\"}";
    const char *new_idx  = "<html>BTGW v2.0.4920</html>";
    uint8_t pex_bin[16384]; /* 4 sectors -> 4 cooperative pex_install_step ticks */
    fill_pattern(pex_bin, sizeof pex_bin, 0x44);

    buf_t fw_img = {0};
    build_signed_fw(&fw_img, 20480, 0x55); /* 5 sectors */

    /* Compute SHA-256 hex strings */
    char h_wifi[65], h_wg[65], h_djs[65], h_bjs[65], h_tjs[65], h_idx[65], h_pex[65], h_fw[65];
    sha256_hex(new_wifi, strlen(new_wifi), h_wifi);
    sha256_hex(new_wg, strlen(new_wg), h_wg);
    sha256_hex(delta_js.buf, delta_js.len, h_djs);
    sha256_hex(base_js, sizeof base_js, h_bjs);
    sha256_hex(new_js, sizeof new_js, h_tjs);
    sha256_hex(new_idx, strlen(new_idx), h_idx);
    sha256_hex(pex_bin, sizeof pex_bin, h_pex);
    sha256_hex(fw_img.buf, fw_img.len, h_fw);

    char manifest[4096];
    int mlen = snprintf(
        manifest, sizeof manifest,
        "{"
        "\"schema\":\"btgw.ota.v1\","
        "\"pkg_id\":\"20261231-modeB-2.0.4920\","
        "\"version\":\"2.0.4920\","
        "\"target\":{\"board\":\"pico2_w\",\"arch\":\"rp2350-riscv\",\"pex_arch\":\"h3\"},"
        "\"staging\":{\"prefer\":\"stream\",\"allow_streaming\":true,\"min_lfs_free_bytes\":32768},"
        "\"tbyb\":{\"mode\":\"auto\",\"timeout_s\":60,\"min_uptime_s\":5,"
        "\"revert_configs_on_fail\":true,"
        "\"gates\":["
          "{\"type\":\"uplink\",\"interface\":\"wifi\",\"timeout_s\":30},"
          "{\"type\":\"icmp_ping\",\"host\":\"10.255.255.1\",\"count\":2,\"timeout_s\":40},"
          "{\"type\":\"ble_ready\",\"timeout_s\":30}"
        "]},"
        "\"steps\":["
          "{\"id\":\"cfg-wifi\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"encoding\":\"raw\","
           "\"size\":%zu,\"sha256\":\"%s\",\"backup\":true},"
          "{\"id\":\"cfg-wg\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wireguard.json\",\"dst\":\"cfg/wireguard.json\",\"encoding\":\"raw\","
           "\"size\":%zu,\"sha256\":\"%s\",\"backup\":true},"
          "{\"id\":\"web-app-js\",\"phase\":\"post_confirm\",\"op\":\"file_delta\","
           "\"file\":\"assets/js/app.js.gz.btgd\",\"dst\":\"web/js/app.js.gz\",\"encoding\":\"btgd\","
           "\"size\":%zu,\"sha256\":\"%s\",\"base_sha256\":\"%s\",\"target_sha256\":\"%s\",\"target_size\":%zu},"
          "{\"id\":\"web-index\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
           "\"file\":\"assets/index.html.gz\",\"dst\":\"web/index.html.gz\",\"encoding\":\"raw\","
           "\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"web-prune\",\"phase\":\"post_confirm\",\"op\":\"file_delete\","
           "\"dst\":\"web/js/obsolete.js.gz\",\"optional\":true},"
          "{\"id\":\"pex-ui\",\"phase\":\"post_confirm\",\"op\":\"pex_install\","
           "\"file\":\"pex/pebble_ui.h3.pex\",\"name\":\"pebble_ui\",\"encoding\":\"raw\","
           "\"size\":%zu,\"sha256\":\"%s\",\"start_after\":true,\"autostart\":true},"
          "{\"id\":\"fw-host\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
           "\"file\":\"fw/btgw.bin\",\"encoding\":\"raw\","
           "\"size\":%zu,\"sha256\":\"%s\",\"arm\":true,\"reboot\":true}"
        "]}",
        strlen(new_wifi), h_wifi,
        strlen(new_wg), h_wg,
        delta_js.len, h_djs, h_bjs, h_tjs, sizeof new_js,
        strlen(new_idx), h_idx,
        sizeof pex_bin, h_pex,
        fw_img.len, h_fw);
    CHECK(mlen > 0 && (size_t)mlen < sizeof manifest, "modeB manifest fits");

    uint8_t msha[32], msig[64];
    sha256(manifest, (size_t)mlen, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", manifest, (size_t)mlen);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "cfg/wifi.json", new_wifi, strlen(new_wifi));
    tar_add_file(&tar, "cfg/wireguard.json", new_wg, strlen(new_wg));
    tar_add_file(&tar, "assets/js/app.js.gz.btgd", delta_js.buf, delta_js.len);
    tar_add_file(&tar, "assets/index.html.gz", new_idx, strlen(new_idx));
    tar_add_file(&tar, "pex/pebble_ui.h3.pex", pex_bin, sizeof pex_bin);
    tar_add_file(&tar, "fw/btgw.bin", fw_img.buf, fw_img.len);
    tar_finish(&tar);

    CHECK(ota_pkg_detect_ustar(tar.buf, tar.len), "detect ustar magic");
    CHECK(!ota_pkg_detect_ustar((const uint8_t *)"BTGB1234", 8), "non-ustar rejected");

    /* Stream in Mode B */
    ota_pkg_io_t pio = make_pkg_io(&dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    opts.mode = OTA_PKG_MODE_STREAM;
    opts.board = "pico2_w";
    opts.arch = "rp2350-riscv";
    opts.pex_arch = "h3";

    ota_pkg_t pkg;
    CHECK(ota_pkg_init(&pkg, &pio, &opts) == OTA_PKG_OK, "modeB init");
    CHECK(feed_pkg_coop(&pkg, &dev, tar.buf, tar.len, 512, true) == OTA_PKG_OK, "modeB feed");

    /* Verify Mode B staged the BTGD delta under ota/stage/deltas/2.btgd */
    CHECK(sim_file_exists(&dev, "ota/stage/deltas/2.btgd"), "modeB delta staged under ota/stage/deltas/<idx>.btgd");

    /* Before finish: live configs and web assets MUST still be untouched! */
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"OldNet\"}"), "live wifi untouched before finish");
    CHECK(!sim_file_exists(&dev, "cfg/wireguard.json"), "new wg absent before finish");
    CHECK(sim_file_eq_buf(&dev, "web/js/app.js.gz", base_js, sizeof base_js), "live js untouched before finish");

    ota_pkg_result_t res;
    CHECK(ota_pkg_finish(&pkg, &res) == OTA_PKG_OK, "modeB finish");
    CHECK(res.has_fw_flash && res.arm && res.reboot && res.has_post_confirm, "modeB result flags");
    CHECK(res.verified_count == pkg.verified_count && res.verified_count >= 8u, "modeB verified_count tracked");
    CHECK(sim_has_event(&dev, "ota.progress", "\"phase\":\"verifying\""), "modeB verifying phase event emitted");
    CHECK(sim_has_event(&dev, "ota.progress", "\"step_op\":\"verify_sig\""), "modeB verify_sig event emitted");
    CHECK(sim_has_event(&dev, "ota.progress", "\"step_op\":\"verify_base\""), "modeB verify_base event emitted");
    CHECK(sim_has_event(&dev, "ota.progress", "\"dst\":\"web/js/app.js.gz\""), "modeB verify_base includes dst");
    CHECK(sim_has_event(&dev, "ota.progress", "\"step_op\":\"verify_member\""), "modeB verify_member event emitted");
    CHECK(dev.fw_sector0_written && dev.armed_slot == 1, "modeB slot 1 armed");
    CHECK(dev.btstack_polls_fw >= 4u, "modeB BTstack polled between FW sectors");

    /* After finish (pre-reboot): new configs live, old wifi backed up, web assets STILL old */
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", new_wifi), "modeB new wifi live");
    CHECK(sim_file_eq_str(&dev, "cfg/wireguard.json", new_wg), "modeB new wg live");
    CHECK(sim_file_eq_str(&dev, "ota/bak/cfg/wifi.json", "{\"ssid\":\"OldNet\"}"), "modeB wifi backup present");
    CHECK(sim_file_eq_buf(&dev, "web/js/app.js.gz", base_js, sizeof base_js), "modeB web asset still old before buy");

    /* Simulate reboot into trial Slot 1 */
    cb_reboot(&dev, true);
    CHECK(dev.active_slot == 1 && dev.buy_pending, "rebooted into trial slot 1");

    /* Early boot recovery MUST NOT revert when buy_pending == true */
    ota_tbyb_io_t tio = make_tbyb_io(&dev);
    CHECK(ota_tbyb_boot_recover(&tio) == 0, "boot_recover is no-op during valid trial boot");

    /* Start TBYB supervisor */
    ota_tbyb_t tbyb;
    uint32_t now = 1000;
    CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "modeB tbyb init");
    CHECK(ota_tbyb_active(&tbyb), "modeB tbyb active");

    /* Advance through TBYB gates: uplink + 2 ICMP replies + ble_ready + min_uptime_s (5s) */
    dev.uplink_ready = false;
    dev.icmp_target_replies = 2;
    dev.ble_ready = false;

    for (int i = 0; i < 3; i++) {
        now += 1000;
        sim_tick_reset(&dev);
        ota_tbyb_poll(&tbyb, now);
        CHECK(dev.tick_sector_erases <= 1u, "tbyb probe tick <= 1 erase");
    }
    CHECK(dev.buy_calls == 0, "not bought while gates still probing");

    /* Bring up uplink + ble_ready, still before min_uptime_s (now = 5000, elapsed = 4s < 5s) */
    dev.uplink_ready = true;
    dev.ble_ready = true;
    now = 5000;
    ota_tbyb_poll(&tbyb, now);
    CHECK(dev.buy_calls == 0, "min_uptime_s enforced before auto buy");

    /* Pass min_uptime_s (now = 6500, elapsed = 5.5s) -> confirm + cooperative post-confirm! */
    now = 6500;
    int guard = 0;
    bool delta_unlinked_immediately = false;
    while (ota_tbyb_active(&tbyb) && guard++ < 250) {
        now += 50;
        sim_tick_reset(&dev);
        ota_phase_t ph_before = tbyb.state.phase;
        ota_tbyb_poll(&tbyb, now);
        sim_record_tick_max(&dev);
        CHECK(dev.tick_sector_erases <= 1u, "ota_tbyb_poll <= 1 flash sector erase per tick");
        if (tbyb.state.phase == OTA_PHASE_INSTALLING_PEX &&
            !sim_file_exists(&dev, "ota/stage/deltas/2.btgd")) {
            delta_unlinked_immediately = true;
        }
        int bucket = 0;
        if (ph_before == OTA_PHASE_APPLYING_DELTAS) bucket = 2;
        else if (ph_before == OTA_PHASE_INSTALLING_PEX) bucket = 3;
        sim_btstack_poll(&dev, bucket);
    }

    CHECK(delta_unlinked_immediately, "modeB ota/stage/deltas/2.btgd unlinked immediately after delta applied");

    CHECK(!ota_tbyb_active(&tbyb), "modeB tbyb finished");
    CHECK(tbyb.state.phase == OTA_PHASE_COMPLETE, "modeB phase complete");
    CHECK(dev.buy_calls == 1 && !dev.buy_pending && dev.bought, "modeB ota_buy() called once");
    CHECK(!sim_file_exists(&dev, "ota/bak/cfg/wifi.json"), "modeB backup removed after buy");
    CHECK(sim_count_prefix(&dev, "ota/stage") == 0, "modeB ota/stage cleaned");

    /* Verify ALL post-confirm mutations */
    CHECK(sim_file_eq_buf(&dev, "web/js/app.js.gz", new_js, sizeof new_js), "modeB BTGD delta applied exactly");
    CHECK(sim_file_eq_str(&dev, "web/index.html.gz", new_idx), "modeB file_put applied");
    CHECK(!sim_file_exists(&dev, "web/js/obsolete.js.gz"), "modeB file_delete removed obsolete file");
    CHECK(strcmp(dev.pex_installed_name, "pebble_ui") == 0 &&
          dev.pex_installed_len == sizeof pex_bin &&
          memcmp(dev.pex_installed_data, pex_bin, sizeof pex_bin) == 0,
          "modeB pex_install exact match");
    CHECK(dev.pex_started && dev.pex_autostart && dev.pex_ticks == 4u, "modeB pex cooperative 4 sectors");
    CHECK(dev.btstack_polls_delta >= 4u, "modeB BTstack polled between delta sectors");
    CHECK(dev.btstack_polls_pex >= 4u, "modeB BTstack polled between PEX sectors");
    CHECK(dev.max_erases_per_tick <= 1u, "modeB global max <= 1 sector erase per tick");
    CHECK(sim_file_exists(&dev, "ota/last_completed.json"), "modeB last_completed.json written");
    CHECK(sim_has_event(&dev, "ota.done", "\"ok\":true"), "modeB ota.done ok:true emitted");
    CHECK(sim_has_event(&dev, "ota.progress", "\"step_op\":\"file_delta\""), "modeB file_delta progress emitted");

    free(delta_js.buf);
    free(fw_img.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Test 2: Mode A (SD-Staged) In-Place Indexing & Execution (ZERO LFS Staging)
 * ============================================================================ */
static void test_mode_a_sd_staged(void) {
    sim_dev_t dev;
    sim_init(&dev);

    fill_pattern(dev.slot[0], 12288, 0x10);
    dev.slot_len[0] = 12288;
    sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"OldSD\"}", 16);

    uint8_t base_js[8192], new_js[8192];
    fill_pattern(base_js, sizeof base_js, 0x30);
    memcpy(new_js, base_js, sizeof new_js);
    for (size_t i = 100; i < sizeof(new_js); i += 400) new_js[i] ^= 0x77u;
    sim_put_file(&dev, "web/js/app.js.gz", base_js, sizeof base_js);

    buf_t delta_js = {0};
    build_btgd_delta(&delta_js, base_js, sizeof base_js, new_js, sizeof new_js, false);

    const char *new_wifi = "{\"ssid\":\"NewSD\"}";
    const char *new_idx  = "<html>SD Mode A</html>";
    uint8_t pex_bin[8192], coproc_bin[6144];
    fill_pattern(pex_bin, sizeof pex_bin, 0x61);
    fill_pattern(coproc_bin, sizeof coproc_bin, 0x71);

    buf_t fw_img = {0};
    build_signed_fw(&fw_img, 12288, 0x81);

    char h_wifi[65], h_djs[65], h_bjs[65], h_tjs[65], h_idx[65], h_pex[65], h_c6[65], h_fw[65];
    sha256_hex(new_wifi, strlen(new_wifi), h_wifi);
    sha256_hex(delta_js.buf, delta_js.len, h_djs);
    sha256_hex(base_js, sizeof base_js, h_bjs);
    sha256_hex(new_js, sizeof new_js, h_tjs);
    sha256_hex(new_idx, strlen(new_idx), h_idx);
    sha256_hex(pex_bin, sizeof pex_bin, h_pex);
    sha256_hex(coproc_bin, sizeof coproc_bin, h_c6);
    sha256_hex(fw_img.buf, fw_img.len, h_fw);

    char manifest[4096];
    int mlen = snprintf(
        manifest, sizeof manifest,
        "{"
        "\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"20261231-modeA-2.0.4921\",\"version\":\"2.0.4921\","
        "\"target\":{\"board\":\"adafruit_fruit_jam\"},"
        "\"staging\":{\"prefer\":\"sd\",\"allow_streaming\":false,\"min_sd_free_bytes\":1048576},"
        "\"tbyb\":{\"mode\":\"auto\",\"timeout_s\":60,\"min_uptime_s\":2,"
        "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"},{\"type\":\"c6_ready\"}]},"
        "\"steps\":["
          "{\"id\":\"cfg-wifi\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"web-js\",\"phase\":\"post_confirm\",\"op\":\"file_delta\","
           "\"file\":\"assets/app.js.gz.btgd\",\"dst\":\"web/js/app.js.gz\",\"encoding\":\"btgd\","
           "\"size\":%zu,\"sha256\":\"%s\",\"base_sha256\":\"%s\",\"target_sha256\":\"%s\",\"target_size\":%zu},"
          "{\"id\":\"web-idx\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
           "\"file\":\"assets/index.html.gz\",\"dst\":\"web/index.html.gz\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"pex-a\",\"phase\":\"post_confirm\",\"op\":\"pex_install\","
           "\"file\":\"pex/usb_meter.h3.pex\",\"name\":\"usb_meter\",\"size\":%zu,\"sha256\":\"%s\","
           "\"start_after\":true,\"autostart\":false},"
          "{\"id\":\"c6-fw\",\"phase\":\"post_confirm\",\"op\":\"coproc_flash\","
           "\"file\":\"coproc/c6.bin.z\",\"encoding\":\"zlib\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"fw\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
           "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}"
        "]}",
        strlen(new_wifi), h_wifi,
        delta_js.len, h_djs, h_bjs, h_tjs, sizeof new_js,
        strlen(new_idx), h_idx,
        sizeof pex_bin, h_pex,
        sizeof coproc_bin, h_c6,
        fw_img.len, h_fw);

    uint8_t msha[32], msig[64];
    sha256(manifest, (size_t)mlen, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", manifest, (size_t)mlen);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "cfg/wifi.json", new_wifi, strlen(new_wifi));
    tar_add_file(&tar, "assets/app.js.gz.btgd", delta_js.buf, delta_js.len);
    tar_add_file(&tar, "assets/index.html.gz", new_idx, strlen(new_idx));
    tar_add_file(&tar, "pex/usb_meter.h3.pex", pex_bin, sizeof pex_bin);
    tar_add_file(&tar, "coproc/c6.bin.z", coproc_bin, sizeof coproc_bin);
    tar_add_file(&tar, "fw/btgw.bin", fw_img.buf, fw_img.len);
    tar_finish(&tar);

    /* Place .ota.tar on simulated SD card */
    snprintf(dev.sd_path, sizeof dev.sd_path, "sd:/ota/20261231-modeA-2.0.4921.ota.tar");
    dev.sd_data = tar.buf;
    dev.sd_len  = tar.len;

    ota_pkg_io_t pio = make_pkg_io(&dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    opts.mode = OTA_PKG_MODE_SD;
    opts.tar_path = dev.sd_path;
    opts.board = "adafruit_fruit_jam";

    ota_pkg_t pkg;
    CHECK(ota_pkg_init(&pkg, &pio, &opts) == OTA_PKG_OK, "modeA init");
    CHECK(feed_pkg_coop(&pkg, &dev, tar.buf, tar.len, 2048, true) == OTA_PKG_OK, "modeA feed");
    CHECK(dev.total_fs_writes == 0u, "modeA performs ZERO LittleFS writes while indexing tar");
    ota_pkg_result_t res;
    CHECK(ota_pkg_finish(&pkg, &res) == OTA_PKG_OK, "modeA finish");
    CHECK(dev.stage_file_creations == 0u, "modeA creates ZERO files in ota/stage/ or ota/manifest.json");
    CHECK(sim_count_prefix(&dev, "ota/stage") == 0, "modeA ota/stage empty");
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", new_wifi), "modeA pre_reboot cfg applied from SD");

    /* Reboot into trial slot & pass auto gates */
    cb_reboot(&dev, true);
    dev.uplink_ready = true;
    dev.c6_ready = true;
    ota_tbyb_io_t tio = make_tbyb_io(&dev);
    ota_tbyb_t tbyb;
    uint32_t now = 1000;
    CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "modeA tbyb init (reads manifest from SD tar)");

    now = 3500;
    int guard = 0;
    while (ota_tbyb_active(&tbyb) && guard++ < 200) {
        now += 50;
        sim_tick_reset(&dev);
        ota_tbyb_poll(&tbyb, now);
        CHECK(dev.tick_sector_erases <= 1u, "modeA post-confirm <= 1 sector erase per tick");
    }

    CHECK(tbyb.state.phase == OTA_PHASE_COMPLETE, "modeA complete");
    CHECK(dev.stage_file_creations == 0u, "modeA ZERO extraction to ota/stage throughout full lifecycle");
    CHECK(sim_file_eq_buf(&dev, "web/js/app.js.gz", new_js, sizeof new_js), "modeA BTGD delta from SD ok");
    CHECK(sim_file_eq_str(&dev, "web/index.html.gz", new_idx), "modeA file_put from SD ok");
    CHECK(memcmp(dev.pex_installed_data, pex_bin, sizeof pex_bin) == 0, "modeA pex_install from SD ok");
    CHECK(sim_file_eq_buf(&dev, "fw/c6/update.bin.z", coproc_bin, sizeof coproc_bin), "modeA coproc promoted from SD");
    CHECK(dev.coproc_flasher_launched, "modeA coproc flasher launched after buy");

    free(delta_js.buf);
    free(fw_img.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Test 3: Security Gates & Bad Member Hash Cleanup
 * ============================================================================ */
static void test_security_gates(void) {
    /* 3a: Invalid manifest.sig rejected BEFORE any flash/FS write */
    {
        sim_dev_t dev;
        sim_init(&dev);
        sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"Orig\"}", 15);
        dev.total_fs_writes = 0;

        const char *cfg = "{\"ssid\":\"Evil\"}";
        char hc[65];
        sha256_hex(cfg, strlen(cfg), hc);
        char m[1024];
        int ml = snprintf(m, sizeof m,
                          "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"bad-sig\",\"version\":\"1.0\","
                          "\"steps\":[{\"id\":\"c\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
                          "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"}]}",
                          strlen(cfg), hc);
        uint8_t bad_sig[64];
        memset(bad_sig, 0xEE, sizeof bad_sig);
        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", bad_sig, 64);
        tar_add_file(&tar, "cfg/wifi.json", cfg, strlen(cfg));
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        int rc = ota_pkg_feed(&pkg, tar.buf, tar.len);
        CHECK(rc == OTA_PKG_ERR_SIG, "invalid manifest.sig rejected");
        CHECK(dev.total_fs_writes == 0u, "zero FS writes on invalid manifest.sig");
        CHECK(dev.fw_erases_total == 0u, "zero flash erases on invalid manifest.sig");
        CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"Orig\"}"), "live wifi untouched");
        free(tar.buf);
    }

    /* 3b: Wrong target.board rejected BEFORE any flash/FS write */
    {
        sim_dev_t dev;
        sim_init(&dev);
        const char *cfg = "{\"ssid\":\"X\"}";
        char hc[65];
        sha256_hex(cfg, strlen(cfg), hc);
        char m[1024];
        int ml = snprintf(m, sizeof m,
                          "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"wrong-board\",\"version\":\"1.0\","
                          "\"target\":{\"board\":\"esp32c5\"},"
                          "\"steps\":[{\"id\":\"c\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
                          "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"}]}",
                          strlen(cfg), hc);
        uint8_t msha[32], msig[64];
        sha256(m, (size_t)ml, msha);
        mock_ecdsa_sign(msha, msig);
        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", msig, 64);
        tar_add_file(&tar, "cfg/wifi.json", cfg, strlen(cfg));
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        opts.board = "pico2_w";
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_BOARD, "wrong target.board rejected");
        CHECK(dev.total_fs_writes == 0u, "zero FS writes on wrong board");
        free(tar.buf);
    }

    /* 3c: base_fw_sha256 mismatch rejected BEFORE any flash erase */
    {
        sim_dev_t dev;
        sim_init(&dev);
        fill_pattern(dev.slot[0], 8192, 0x11);
        dev.slot_len[0] = 8192;

        uint8_t fake_delta[128] = "BTGD";
        char hd[65];
        sha256_hex(fake_delta, sizeof fake_delta, hd);
        char m[1024];
        int ml = snprintf(m, sizeof m,
                          "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"bad-base\",\"version\":\"1.0\","
                          "\"target\":{\"base_fw_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
                          "\"steps\":[{\"id\":\"fw\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
                          "\"file\":\"fw/app.btgd\",\"encoding\":\"btgd\",\"size\":%zu,\"sha256\":\"%s\"}]}",
                          sizeof fake_delta, hd);
        uint8_t msha[32], msig[64];
        sha256(m, (size_t)ml, msha);
        mock_ecdsa_sign(msha, msig);
        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", msig, 64);
        tar_add_file(&tar, "fw/app.btgd", fake_delta, sizeof fake_delta);
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_BASE_FW, "base_fw_sha256 mismatch rejected");
        CHECK(dev.fw_erases_total == 0u, "zero flash erases on base_fw_sha256 mismatch");
        free(tar.buf);
    }

    /* 3d: Unsigned non-FW allowed ONLY when allow_unsigned=true AND dev mode;
     *     unsigned FW ALWAYS rejected (even in dev mode with allow_unsigned=true)! */
    {
        const char *idx = "<html>unsigned dev asset</html>";
        char hi[65];
        sha256_hex(idx, strlen(idx), hi);
        char m[1024];
        int ml = snprintf(m, sizeof m,
                          "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"dev-unsigned\",\"version\":\"1.0\","
                          "\"steps\":[{\"id\":\"w\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
                          "\"file\":\"assets/index.html\",\"dst\":\"web/index.html\",\"size\":%zu,\"sha256\":\"%s\"}]}",
                          strlen(idx), hi);
        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        /* NO manifest.sig */
        tar_add_file(&tar, "assets/index.html", idx, strlen(idx));
        tar_finish(&tar);

        /* Prod mode (dev_unsigned_enabled=false) rejects even with allow_unsigned=true */
        sim_dev_t dev;
        sim_init(&dev);
        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        opts.allow_unsigned = true;
        opts.dev_unsigned_enabled = false;
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_SIG, "unsigned rejected in prod mode");
        CHECK(dev.total_fs_writes == 0u, "zero FS writes on prod unsigned reject");

        /* Dev mode with allow_unsigned=false rejects */
        sim_init(&dev);
        pio = make_pkg_io(&dev);
        ota_pkg_opts_init(&opts);
        opts.allow_unsigned = false;
        opts.dev_unsigned_enabled = true;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_SIG, "unsigned rejected without allow_unsigned");

        /* Dev mode with allow_unsigned=true accepts non-FW package */
        sim_init(&dev);
        pio = make_pkg_io(&dev);
        ota_pkg_opts_init(&opts);
        opts.allow_unsigned = true;
        opts.dev_unsigned_enabled = true;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_OK, "dev allow_unsigned accepts non-FW");
        CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_OK, "dev allow_unsigned finish ok");
        free(tar.buf);

        /* Unsigned FW package ALWAYS rejected even in dev mode with allow_unsigned=true! */
        buf_t fw = {0};
        build_signed_fw(&fw, 8192, 0x99);
        char hfw[65];
        sha256_hex(fw.buf, fw.len, hfw);
        int ml2 = snprintf(m, sizeof m,
                           "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"unsigned-fw\",\"version\":\"1.0\","
                           "\"steps\":[{\"id\":\"f\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
                           "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}]}",
                           fw.len, hfw);
        buf_t tar_fw = {0};
        tar_add_file(&tar_fw, "manifest.json", m, (size_t)ml2);
        tar_add_file(&tar_fw, "fw/btgw.bin", fw.buf, fw.len);
        tar_finish(&tar_fw);

        sim_init(&dev);
        pio = make_pkg_io(&dev);
        ota_pkg_opts_init(&opts);
        opts.allow_unsigned = true;
        opts.dev_unsigned_enabled = true;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar_fw.buf, tar_fw.len) == OTA_PKG_ERR_SIG, "unsigned FW ALWAYS rejected");
        CHECK(dev.fw_erases_total == 0u, "zero flash erases on unsigned FW");
        free(fw.buf);
        free(tar_fw.buf);
    }

    /* 3e: Bad member SHA-256 aborts cleanly and cleans ota/stage/ */
    {
        sim_dev_t dev;
        sim_init(&dev);
        sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"KeepMe\"}", 17);

        const char *cfg = "{\"ssid\":\"Staged\"}";
        const char *idx = "<html>GoodContent</html>";
        char hc[65], hi[65];
        sha256_hex(cfg, strlen(cfg), hc);
        sha256_hex(idx, strlen(idx), hi);

        char m[1024];
        int ml = snprintf(
            m, sizeof m,
            "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"bad-hash\",\"version\":\"1.0\","
            "\"steps\":["
              "{\"id\":\"c\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
               "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"},"
              "{\"id\":\"w\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
               "\"file\":\"assets/index.html\",\"dst\":\"web/index.html\",\"size\":%zu,\"sha256\":\"%s\"}"
            "]}",
            strlen(cfg), hc, strlen(idx), hi);
        uint8_t msha[32], msig[64];
        sha256(m, (size_t)ml, msha);
        mock_ecdsa_sign(msha, msig);

        /* Corrupt 1 byte of assets/index.html inside the tar */
        char corrupt_idx[64];
        snprintf(corrupt_idx, sizeof corrupt_idx, "%s", idx);
        corrupt_idx[5] ^= 0xFF;

        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", msig, 64);
        tar_add_file(&tar, "cfg/wifi.json", cfg, strlen(cfg));
        tar_add_file(&tar, "assets/index.html", corrupt_idx, strlen(idx));
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_HASH, "corrupt member caught by SHA-256");
        CHECK(sim_count_prefix(&dev, "ota/stage") == 0, "ota/stage cleaned on bad member hash");
        CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KeepMe\"}"), "live wifi untouched on bad hash");
        free(tar.buf);
    }

    /* 3f: stage_chain.requires_pkg_id enforcement */
    {
        sim_dev_t dev;
        sim_init(&dev);
        const char *idx = "stage2";
        char hi[65];
        sha256_hex(idx, strlen(idx), hi);
        char m[1024];
        int ml = snprintf(
            m, sizeof m,
            "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"stage-2\",\"version\":\"1.0\","
            "\"stage_chain\":{\"index\":2,\"total\":2,\"requires_pkg_id\":\"stage-1\"},"
            "\"steps\":[{\"id\":\"w\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
            "\"file\":\"assets/a\",\"dst\":\"web/a\",\"size\":%zu,\"sha256\":\"%s\"}]}",
            strlen(idx), hi);
        uint8_t msha[32], msig[64];
        sha256(m, (size_t)ml, msha);
        mock_ecdsa_sign(msha, msig);
        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", msig, 64);
        tar_add_file(&tar, "assets/a", idx, strlen(idx));
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_CHAIN, "requires_pkg_id missing rejected");

        /* Now satisfy requires_pkg_id via ota/last_completed.json */
        sim_put_file(&dev, "ota/last_completed.json", "{\"pkg_id\":\"stage-1\"}", 20);
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_OK, "requires_pkg_id match accepted");
        CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_OK, "stage-2 finish ok");
        free(tar.buf);
    }
}

/* ============================================================================
 *  Test 4: Mid-Stream Truncation Aborts Cleanly
 * ============================================================================ */
static void test_midstream_truncation(void) {
    sim_dev_t dev;
    sim_init(&dev);
    sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"Stable\"}", 17);

    const char *new_wifi = "{\"ssid\":\"Truncated\"}";
    buf_t fw = {0};
    build_signed_fw(&fw, 12288, 0x33);

    char hw[65], hfw[65];
    sha256_hex(new_wifi, strlen(new_wifi), hw);
    sha256_hex(fw.buf, fw.len, hfw);
    char m[1024];
    int ml = snprintf(
        m, sizeof m,
        "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"trunc-test\",\"version\":\"1.0\","
        "\"steps\":["
          "{\"id\":\"c\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"f\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
           "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}"
        "]}",
        strlen(new_wifi), hw, fw.len, hfw);
    uint8_t msha[32], msig[64];
    sha256(m, (size_t)ml, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", m, (size_t)ml);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "cfg/wifi.json", new_wifi, strlen(new_wifi));
    tar_add_file(&tar, "fw/btgw.bin", fw.buf, fw.len);
    tar_finish(&tar);

    ota_pkg_io_t pio = make_pkg_io(&dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    ota_pkg_t pkg;
    ota_pkg_init(&pkg, &pio, &opts);

    /* Feed only 70% of the archive (drops mid-firmware stream!) */
    size_t cut = (tar.len * 7u) / 10u;
    CHECK(ota_pkg_feed(&pkg, tar.buf, cut) == OTA_PKG_OK, "partial feed ok");
    CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_ERR_TAR, "truncated finish returns error");
    CHECK(!dev.fw_sector0_written && dev.armed_slot == -1, "inactive slot NOT armed on truncation");
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"Stable\"}"), "live wifi untouched on truncation");
    CHECK(sim_count_prefix(&dev, "ota/stage") == 0, "ota/stage cleaned on truncation");
    CHECK(!sim_file_exists(&dev, "ota/state.json"), "ota/state.json not created on truncation");

    free(fw.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Helper: Stage a full FW + cfg_put (wifi overwrite + wg create) + web asset
 * ============================================================================ */
static void install_trial_package(sim_dev_t *dev, const char *tbyb_json,
                                  const char *pkg_id) {
    sim_init(dev);
    fill_pattern(dev->slot[0], 8192, 0x01);
    dev->slot_len[0] = 8192;
    sim_put_file(dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}", 20);
    sim_put_file(dev, "web/index.html.gz", "OLD_WEB", 7);

    const char *new_wifi = "{\"ssid\":\"TrialBadNet\"}";
    const char *new_wg   = "{\"endpoint\":\"198.51.100.1:51820\"}";
    const char *new_web  = "NEW_WEB";
    buf_t fw = {0};
    build_signed_fw(&fw, 8192, 0x77);

    char hw[65], hwg[65], hweb[65], hfw[65];
    sha256_hex(new_wifi, strlen(new_wifi), hw);
    sha256_hex(new_wg, strlen(new_wg), hwg);
    sha256_hex(new_web, strlen(new_web), hweb);
    sha256_hex(fw.buf, fw.len, hfw);

    char m[2048];
    int ml = snprintf(
        m, sizeof m,
        "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"%s\",\"version\":\"2.0.9\","
        "\"tbyb\":%s,"
        "\"steps\":["
          "{\"id\":\"c1\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"c2\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wireguard.json\",\"dst\":\"cfg/wireguard.json\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"w1\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
           "\"file\":\"assets/index.html.gz\",\"dst\":\"web/index.html.gz\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"f1\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
           "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}"
        "]}",
        pkg_id, tbyb_json,
        strlen(new_wifi), hw,
        strlen(new_wg), hwg,
        strlen(new_web), hweb,
        fw.len, hfw);

    uint8_t msha[32], msig[64];
    sha256(m, (size_t)ml, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", m, (size_t)ml);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "cfg/wifi.json", new_wifi, strlen(new_wifi));
    tar_add_file(&tar, "cfg/wireguard.json", new_wg, strlen(new_wg));
    tar_add_file(&tar, "assets/index.html.gz", new_web, strlen(new_web));
    tar_add_file(&tar, "fw/btgw.bin", fw.buf, fw.len);
    tar_finish(&tar);

    ota_pkg_io_t pio = make_pkg_io(dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    ota_pkg_t pkg;
    ota_pkg_init(&pkg, &pio, &opts);
    CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_OK, "install_trial feed");
    CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_OK, "install_trial finish");

    free(fw.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Test 5: TBYB Manual Mode & Hybrid Mode
 * ============================================================================ */
static void test_tbyb_manual_and_hybrid(void) {
    /* 5a: Manual mode ignores auto gates, rejects disallowed channel, confirms on allowed channel */
    {
        sim_dev_t dev;
        install_trial_package(
            &dev,
            "{\"mode\":\"manual\",\"timeout_s\":60,\"min_uptime_s\":0,"
            "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"}],"
            "\"manual_channels\":[\"pipe\",\"mcumgr_ble\"]}",
            "manual-pkg");
        cb_reboot(&dev, true);
        dev.uplink_ready = true; /* Auto gate would pass, but manual mode MUST ignore it! */

        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "manual init");

        for (int i = 0; i < 5; i++) {
            now += 1000;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(dev.probe_calls == 0, "manual mode ignores auto gates");
        CHECK(dev.buy_calls == 0 && tbyb.state.phase == OTA_PHASE_AWAITING_CONFIRM,
              "manual mode never self-confirms");

        /* Reject disallowed channel */
        CHECK(ota_tbyb_confirm(&tbyb, "mcumgr_udp") == OTA_TBYB_ERR_CHANNEL,
              "manual mode rejects disallowed channel");
        CHECK(dev.buy_calls == 0, "still not bought after disallowed channel");

        /* Confirm on allowed channel */
        CHECK(ota_tbyb_confirm(&tbyb, "mcumgr_ble") == OTA_TBYB_OK,
              "manual mode accepts allowed channel");
        int guard = 0;
        while (ota_tbyb_active(&tbyb) && guard++ < 50) {
            now += 100;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(tbyb.state.phase == OTA_PHASE_COMPLETE && dev.buy_calls == 1,
              "manual confirm completes & buys");
        CHECK(sim_file_eq_str(&dev, "web/index.html.gz", "NEW_WEB"),
              "manual post_confirm applied");
    }

    /* 5b: Hybrid mode (require_gates_for_manual=true): requires gates PASS + manual confirm */
    {
        sim_dev_t dev;
        install_trial_package(
            &dev,
            "{\"mode\":\"hybrid\",\"timeout_s\":60,\"min_uptime_s\":2,"
            "\"require_gates_for_manual\":true,"
            "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"},{\"type\":\"ble_ready\"}],"
            "\"manual_channels\":[\"pipe\"]}",
            "hybrid-pkg");
        cb_reboot(&dev, true);
        dev.uplink_ready = false;
        dev.ble_ready = false;

        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "hybrid init");
        ota_tbyb_poll(&tbyb, now + 500); /* TRIAL_BOOT -> PROBING_TBYB */
        ota_tbyb_poll(&tbyb, now + 1000);

        /* Early confirm BEFORE gates pass must be rejected */
        CHECK(ota_tbyb_confirm(&tbyb, "pipe") == OTA_TBYB_ERR_GATES_PENDING,
              "hybrid rejects early confirm while gates pending");

        /* Pass all gates & min_uptime_s: hybrid MUST STILL wait for manual confirm */
        dev.uplink_ready = true;
        dev.ble_ready = true;
        now = 4000;
        ota_tbyb_poll(&tbyb, now);
        CHECK(tbyb.gates_all_passed, "hybrid gates all passed");
        CHECK(dev.buy_calls == 0 && tbyb.state.phase == OTA_PHASE_AWAITING_CONFIRM,
              "hybrid awaits explicit confirm after gates pass");

        /* Disallowed channel rejected, allowed channel confirms */
        CHECK(ota_tbyb_confirm(&tbyb, "mcumgr_udp") == OTA_TBYB_ERR_CHANNEL,
              "hybrid rejects disallowed channel");
        CHECK(ota_tbyb_confirm(&tbyb, "pipe") == OTA_TBYB_OK,
              "hybrid accepts allowed channel once gates passed");
        int guard = 0;
        while (ota_tbyb_active(&tbyb) && guard++ < 50) {
            now += 100;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(tbyb.state.phase == OTA_PHASE_COMPLETE && dev.buy_calls == 1,
              "hybrid completes & buys");
    }
}

/* ============================================================================
 *  Test 6: TBYB Timeout Rollback
 * ============================================================================ */
static void test_tbyb_timeout_rollback(void) {
    sim_dev_t dev;
    install_trial_package(
        &dev,
        "{\"mode\":\"auto\",\"timeout_s\":30,\"min_uptime_s\":5,"
        "\"revert_configs_on_fail\":true,"
        "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"}]}",
        "timeout-pkg");
    cb_reboot(&dev, true);
    dev.uplink_ready = false; /* Bad Wi-Fi credentials -> uplink never comes up! */

    /* Confirm trial configs are currently live before timeout */
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"TrialBadNet\"}"), "trial wifi live");
    CHECK(sim_file_exists(&dev, "cfg/wireguard.json"), "trial wg created");

    ota_tbyb_io_t tio = make_tbyb_io(&dev);
    ota_tbyb_t tbyb;
    uint32_t now = 1000;
    CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "timeout init");
    ota_tbyb_poll(&tbyb, 2000);  /* TRIAL_BOOT -> PROBING_TBYB */
    ota_tbyb_poll(&tbyb, 15000); /* still probing */
    CHECK(ota_tbyb_active(&tbyb) && dev.reboot_calls == 1, "still probing before timeout");

    /* Expire 30s timeout (now = 32000, elapsed = 31s >= 30s) */
    ota_tbyb_poll(&tbyb, 32000);

    CHECK(!ota_tbyb_active(&tbyb), "tbyb stopped on timeout");
    CHECK(tbyb.state.phase == OTA_PHASE_REVERTED, "phase is reverted");
    CHECK(dev.buy_calls == 0, "ota_buy NOT called on timeout");
    CHECK(dev.reboot_calls == 2 && !dev.last_reboot_flash_update, "revert reboot(false) requested");
    CHECK(dev.active_slot == 0 && !dev.buy_pending, "reverted back to slot 0");
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}"),
          "original cfg/wifi.json restored on timeout");
    CHECK(!sim_file_exists(&dev, "cfg/wireguard.json"),
          "newly created cfg/wireguard.json deleted on timeout");
    CHECK(sim_file_eq_str(&dev, "web/index.html.gz", "OLD_WEB"),
          "old web assets untouched on timeout");
    CHECK(sim_count_prefix(&dev, "ota/stage") == 0, "ota/stage cleaned on timeout");
    CHECK(sim_has_event(&dev, "ota.done", "\"ok\":false"), "ota.done ok:false emitted on revert");
}

/* ============================================================================
 *  Test 7: Hard-Crash / Power-Loss Recovery (ota_tbyb_boot_recover)
 * ============================================================================ */
static void test_hard_crash_recovery(void) {
    sim_dev_t dev;
    install_trial_package(
        &dev,
        "{\"mode\":\"auto\",\"timeout_s\":60,\"min_uptime_s\":5,"
        "\"revert_configs_on_fail\":true,"
        "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"}]}",
        "crash-pkg");

    /* Boot into trial slot 1, enter trial_boot, then ABRUPTLY HARD CRASH / POWER LOSS! */
    cb_reboot(&dev, true);
    ota_tbyb_io_t tio = make_tbyb_io(&dev);
    ota_tbyb_t tbyb;
    CHECK(ota_tbyb_init(&tbyb, &tio, 1000) == OTA_TBYB_OK, "crash test trial init");
    CHECK(tbyb.state.phase == OTA_PHASE_TRIAL_BOOT, "state.json persisted trial_boot");

    /* Verify bad trial configs are on LittleFS right before crash */
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"TrialBadNet\"}"), "bad wifi on flash");
    CHECK(sim_file_exists(&dev, "cfg/wireguard.json"), "new wg on flash");

    /* Simulate boot ROM / hardware watchdog booting PREVIOUS slot 0 with !buy_pending() */
    dev.active_slot = 0;
    dev.buy_pending = false;

    /* Early in boot BEFORE wifi_init()/wg_init(): call ota_tbyb_boot_recover()! */
    int rec = ota_tbyb_boot_recover(&tio);
    CHECK(rec == 1, "ota_tbyb_boot_recover detected crash and recovered");
    CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}"),
          "boot_recover restored original cfg/wifi.json BEFORE wifi_init");
    CHECK(!sim_file_exists(&dev, "cfg/wireguard.json"),
          "boot_recover deleted newly created cfg/wireguard.json BEFORE wg_init");
    CHECK(sim_file_eq_str(&dev, "web/index.html.gz", "OLD_WEB"),
          "boot_recover preserved old web assets");
    CHECK(sim_count_prefix(&dev, "ota/stage") == 0, "boot_recover cleaned ota/stage");

    /* Verify persisted state.json now says phase: "reverted", error: "crash_or_watchdog" */
    ota_tbyb_state_t st;
    CHECK(ota_tbyb_state_load(&tio, &st) == OTA_TBYB_OK, "reload state.json after recovery");
    CHECK(st.phase == OTA_PHASE_REVERTED, "state.json phase == reverted");
    CHECK(strcmp(st.error, "crash_or_watchdog") == 0, "state.json reason == crash_or_watchdog");

    /* Subsequent boot_recover call is a clean no-op */
    CHECK(ota_tbyb_boot_recover(&tio) == 0, "second boot_recover is no-op");
}

/* ============================================================================
 *  Test 8: State JSON Round-Trip + Cooperative Non-Starvation Stress Check
 * ============================================================================ */
static void test_state_roundtrip_and_coop_btgd_fw(void) {
    /* 8a: ota/state.json zero-heap serialize / deserialize round-trip */
    ota_tbyb_state_t a, b;
    memset(&a, 0, sizeof a);
    snprintf(a.schema, sizeof a.schema, "btgw.ota.state.v1");
    snprintf(a.pkg_id, sizeof a.pkg_id, "20261231-roundtrip-1");
    snprintf(a.version, sizeof a.version, "2.0.5000");
    a.mode = OTA_PKG_MODE_SD;
    snprintf(a.tar_path, sizeof a.tar_path, "sd:/ota/pkg.ota.tar");
    for (int i = 0; i < 32; i++) a.manifest_sha256[i] = (uint8_t)(i * 7u);
    a.has_manifest_sha256 = true;
    a.phase = OTA_PHASE_ROLLING_BACK_COPROC;
    a.next_step = 4;
    a.armed_slot = 1;
    a.prev_slot = 0;
    a.has_fw_flash = true;
    a.coproc_flashed = true;
    a.coproc_rollback_needed = true;
    a.coproc_target = OTA_COPROC_CYW43439;
    snprintf(a.cfg_backed_up[0], OTA_PKG_PATH_MAX, "cfg/wifi.json");
    a.cfg_backed_up_count = 1;
    snprintf(a.cfg_created[0], OTA_PKG_PATH_MAX, "cfg/wireguard.json");
    a.cfg_created_count = 1;
    a.step_offsets[0] = 2048;
    a.step_offsets[1] = 4096;
    a.step_offset_count = 2;
    a.tbyb_deadline_ms = 120000;
    snprintf(a.error, sizeof a.error, "none");

    char buf[2048];
    int n = ota_tbyb_state_serialize(&a, buf, sizeof buf);
    CHECK(n > 0, "state serialize ok");
    CHECK(ota_tbyb_state_deserialize(buf, (size_t)n, &b) == OTA_TBYB_OK, "state deserialize ok");
    CHECK(strcmp(a.pkg_id, b.pkg_id) == 0 && strcmp(a.tar_path, b.tar_path) == 0, "state strings match");
    CHECK(a.mode == b.mode && a.phase == b.phase && a.next_step == b.next_step, "state enums match");
    CHECK(a.armed_slot == b.armed_slot && a.prev_slot == b.prev_slot && a.has_fw_flash == b.has_fw_flash,
          "state slots match");
    CHECK(a.coproc_flashed == b.coproc_flashed &&
          a.coproc_rollback_needed == b.coproc_rollback_needed &&
          a.coproc_target == b.coproc_target,
          "state coproc fields match");
    CHECK(memcmp(a.manifest_sha256, b.manifest_sha256, 32) == 0, "state manifest_sha256 match");
    CHECK(b.cfg_backed_up_count == 1 && strcmp(b.cfg_backed_up[0], "cfg/wifi.json") == 0, "state backed_up match");
    CHECK(b.cfg_created_count == 1 && strcmp(b.cfg_created[0], "cfg/wireguard.json") == 0, "state created match");
    CHECK(b.step_offset_count == 2 && b.step_offsets[1] == 4096u, "state step_offsets match");

    /* 8b: BTGD firmware delta with valid base_fw_sha256 + 1-sector-per-tick check */
    sim_dev_t dev;
    sim_init(&dev);
    uint8_t base_fw[16384], target_fw[16384];
    fill_pattern(base_fw, sizeof base_fw, 0xA1);
    memcpy(target_fw, base_fw, sizeof target_fw);
    for (size_t i = 512; i < sizeof target_fw; i += 1024) target_fw[i] ^= 0x55u;
    memcpy(dev.slot[0], base_fw, sizeof base_fw);
    dev.slot_len[0] = sizeof base_fw;

    buf_t fw_delta = {0};
    build_btgd_delta(&fw_delta, base_fw, sizeof base_fw, target_fw, sizeof target_fw, true);

    char hb[65], ht[65], hd[65];
    sha256_hex(base_fw, sizeof base_fw, hb);
    sha256_hex(target_fw, sizeof target_fw, ht);
    sha256_hex(fw_delta.buf, fw_delta.len, hd);

    char m[1024];
    int ml = snprintf(
        m, sizeof m,
        "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"btgd-fw-coop\",\"version\":\"2.1.0\","
        "\"target\":{\"base_fw_sha256\":\"%s\"},"
        "\"steps\":[{\"id\":\"fw\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
        "\"file\":\"fw/app.btgd\",\"encoding\":\"btgd\",\"size\":%zu,"
        "\"sha256\":\"%s\",\"base_sha256\":\"%s\",\"target_sha256\":\"%s\",\"target_size\":%zu}]}",
        hb, fw_delta.len, hd, hb, ht, sizeof target_fw);
    uint8_t msha[32], msig[64];
    sha256(m, (size_t)ml, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", m, (size_t)ml);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "fw/app.btgd", fw_delta.buf, fw_delta.len);
    tar_finish(&tar);

    ota_pkg_io_t pio = make_pkg_io(&dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    ota_pkg_t pkg;
    ota_pkg_init(&pkg, &pio, &opts);
    /* Feed 64-byte chunks (realistic BLE/serial SMP MTU) and assert <= 1 sector erase per tick */
    CHECK(feed_pkg_coop(&pkg, &dev, tar.buf, tar.len, 64, true) == OTA_PKG_OK, "btgd fw coop feed");
    CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_OK, "btgd fw finish");
    CHECK(dev.armed_slot == 1 && dev.slot_len[1] == sizeof target_fw &&
          memcmp(dev.slot[1], target_fw, sizeof target_fw) == 0,
          "btgd fw reconstructed target matches byte-for-byte");
    CHECK(dev.max_erases_per_tick <= 1u, "btgd fw max <= 1 sector erase per tick");

    free(fw_delta.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Test 9: Upfront Pre-Commit base_sha256 Drift Rejection (Web Asset & PEX)
 * ============================================================================ */
static void test_precommit_base_sha256_drift(void) {
    /* 9a: Web asset has drifted from manifest base_sha256 -> rejected BEFORE any FS/flash write */
    {
        sim_dev_t dev;
        sim_init(&dev);
        fill_pattern(dev.slot[0], 8192, 0x11);
        dev.slot_len[0] = 8192;
        sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"KeepOriginal\"}", 23);

        uint8_t expected_base[4096], drifted_base[4096], target_js[4096];
        fill_pattern(expected_base, sizeof expected_base, 0x20);
        memcpy(drifted_base, expected_base, sizeof drifted_base);
        drifted_base[123] ^= 0xFFu; /* On-flash web asset drifted! */
        memcpy(target_js, expected_base, sizeof target_js);
        target_js[500] ^= 0xAAu;
        sim_put_file(&dev, "web/js/app.js.gz", drifted_base, sizeof drifted_base);
        dev.total_fs_writes = 0;

        buf_t delta_js = {0};
        build_btgd_delta(&delta_js, expected_base, sizeof expected_base,
                         target_js, sizeof target_js, false);
        const char *new_wifi = "{\"ssid\":\"ShouldNeverApply\"}";
        buf_t fw = {0};
        build_signed_fw(&fw, 8192, 0x44);

        char hw[65], hd[65], hb[65], ht[65], hfw[65];
        sha256_hex(new_wifi, strlen(new_wifi), hw);
        sha256_hex(delta_js.buf, delta_js.len, hd);
        sha256_hex(expected_base, sizeof expected_base, hb);
        sha256_hex(target_js, sizeof target_js, ht);
        sha256_hex(fw.buf, fw.len, hfw);

        char m[2048];
        int ml = snprintf(
            m, sizeof m,
            "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"drift-web\",\"version\":\"2.0.10\","
            "\"steps\":["
              "{\"id\":\"c\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
               "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"},"
              "{\"id\":\"d\",\"phase\":\"post_confirm\",\"op\":\"file_delta\","
               "\"file\":\"assets/app.js.gz.btgd\",\"dst\":\"web/js/app.js.gz\",\"encoding\":\"btgd\","
               "\"size\":%zu,\"sha256\":\"%s\",\"base_sha256\":\"%s\",\"target_sha256\":\"%s\",\"target_size\":%zu},"
              "{\"id\":\"f\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
               "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}"
            "]}",
            strlen(new_wifi), hw,
            delta_js.len, hd, hb, ht, sizeof target_js,
            fw.len, hfw);
        uint8_t msha[32], msig[64];
        sha256(m, (size_t)ml, msha);
        mock_ecdsa_sign(msha, msig);

        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", msig, 64);
        tar_add_file(&tar, "cfg/wifi.json", new_wifi, strlen(new_wifi));
        tar_add_file(&tar, "assets/app.js.gz.btgd", delta_js.buf, delta_js.len);
        tar_add_file(&tar, "fw/btgw.bin", fw.buf, fw.len);
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_BASE_FILE,
              "drifted web asset base_sha256 rejected upfront");
        CHECK(strcmp(pkg.fail_step_id, "d") == 0 && strcmp(pkg.fail_dst, "web/js/app.js.gz") == 0,
              "drifted web asset records exact failing step_id and dst");
        CHECK(sim_has_event(&dev, "ota.progress", "\"step_op\":\"verify_base\""),
              "verify_base event emitted even on drift failure");
        CHECK(dev.total_fs_writes == 0u, "zero FS writes when web asset base_sha256 drifts");
        CHECK(dev.fw_erases_total == 0u, "zero FW flash erases when web asset base_sha256 drifts");
        CHECK(dev.armed_slot == -1, "slot NOT armed when web asset base_sha256 drifts");
        CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KeepOriginal\"}"),
              "live wifi config untouched on web asset drift");

        free(delta_js.buf);
        free(fw.buf);
        free(tar.buf);
    }

    /* 9b: PEX base file drifted -> rejected BEFORE any FS/flash write */
    {
        sim_dev_t dev;
        sim_init(&dev);
        sim_put_file(&dev, "cfg/wifi.json", "{\"ssid\":\"KeepOriginal\"}", 23);

        uint8_t expected_pex[8192], drifted_pex[8192], new_pex[8192];
        fill_pattern(expected_pex, sizeof expected_pex, 0x31);
        memcpy(drifted_pex, expected_pex, sizeof drifted_pex);
        drifted_pex[4096] ^= 0x01u;
        memcpy(new_pex, expected_pex, sizeof new_pex);
        new_pex[100] ^= 0x77u;
        sim_put_file(&dev, "pex/pebble_ui.h3.pex", drifted_pex, sizeof drifted_pex);
        dev.total_fs_writes = 0;

        buf_t delta_pex = {0};
        build_btgd_delta(&delta_pex, expected_pex, sizeof expected_pex,
                         new_pex, sizeof new_pex, false);

        char hd[65], hb[65], ht[65];
        sha256_hex(delta_pex.buf, delta_pex.len, hd);
        sha256_hex(expected_pex, sizeof expected_pex, hb);
        sha256_hex(new_pex, sizeof new_pex, ht);

        char m[2048];
        int ml = snprintf(
            m, sizeof m,
            "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"drift-pex\",\"version\":\"2.0.11\","
            "\"target\":{\"pex_arch\":\"h3\"},"
            "\"steps\":["
              "{\"id\":\"p\",\"phase\":\"post_confirm\",\"op\":\"pex_install\","
               "\"name\":\"pebble_ui\",\"file\":\"pex/pebble_ui.h3.pex.btgd\",\"encoding\":\"btgd\","
               "\"size\":%zu,\"sha256\":\"%s\",\"base_sha256\":\"%s\",\"target_sha256\":\"%s\",\"target_size\":%zu}"
            "]}",
            delta_pex.len, hd, hb, ht, sizeof new_pex);
        uint8_t msha[32], msig[64];
        sha256(m, (size_t)ml, msha);
        mock_ecdsa_sign(msha, msig);

        buf_t tar = {0};
        tar_add_file(&tar, "manifest.json", m, (size_t)ml);
        tar_add_file(&tar, "manifest.sig", msig, 64);
        tar_add_file(&tar, "pex/pebble_ui.h3.pex.btgd", delta_pex.buf, delta_pex.len);
        tar_finish(&tar);

        ota_pkg_io_t pio = make_pkg_io(&dev);
        ota_pkg_opts_t opts;
        ota_pkg_opts_init(&opts);
        opts.pex_arch = "h3";
        ota_pkg_t pkg;
        ota_pkg_init(&pkg, &pio, &opts);
        CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_ERR_BASE_FILE,
              "drifted PEX base_sha256 rejected upfront");
        CHECK(strcmp(pkg.fail_step_id, "p") == 0 && strcmp(pkg.fail_dst, "pex/pebble_ui.h3.pex") == 0,
              "drifted PEX records exact failing step_id and dst");
        CHECK(dev.total_fs_writes == 0u, "zero FS writes when PEX base_sha256 drifts");

        free(delta_pex.buf);
        free(tar.buf);
    }
}

/* ============================================================================
 *  Test 10: Binary PEX Module BTGD Delta (pex_install with encoding: "btgd")
 * ============================================================================ */
static void test_pex_btgd_delta(void) {
    sim_dev_t dev;
    sim_init(&dev);
    fill_pattern(dev.slot[0], 8192, 0x05);
    dev.slot_len[0] = 8192;

    /* Existing 16 KB binary PEX module (4 flash sectors) cached on LittleFS */
    uint8_t base_pex[16384], new_pex[16384];
    fill_pattern(base_pex, sizeof base_pex, 0x60);
    memcpy(new_pex, base_pex, sizeof new_pex);
    for (size_t i = 64; i < sizeof new_pex; i += 768) {
        new_pex[i]     ^= 0x5Au;
        new_pex[i + 1] ^= 0xC3u;
    }
    sim_put_file(&dev, "pex/pebble_ui.h3.pex", base_pex, sizeof base_pex);

    buf_t delta_pex = {0};
    build_btgd_delta(&delta_pex, base_pex, sizeof base_pex, new_pex, sizeof new_pex, false);

    buf_t fw = {0};
    build_signed_fw(&fw, 8192, 0x66);

    char hd[65], hb[65], ht[65], hfw[65];
    sha256_hex(delta_pex.buf, delta_pex.len, hd);
    sha256_hex(base_pex, sizeof base_pex, hb);
    sha256_hex(new_pex, sizeof new_pex, ht);
    sha256_hex(fw.buf, fw.len, hfw);

    char m[2048];
    int ml = snprintf(
        m, sizeof m,
        "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"pex-btgd-pkg\",\"version\":\"2.0.50\","
        "\"target\":{\"pex_arch\":\"h3\"},"
        "\"tbyb\":{\"mode\":\"auto\",\"timeout_s\":60,\"min_uptime_s\":1,"
        "\"gates\":[{\"type\":\"ble_ready\"}]},"
        "\"steps\":["
          "{\"id\":\"pex-delta\",\"phase\":\"post_confirm\",\"op\":\"pex_install\","
           "\"name\":\"pebble_ui\",\"file\":\"pex/pebble_ui.h3.pex.btgd\","
           "\"base_path\":\"pex/pebble_ui.h3.pex\",\"encoding\":\"btgd\","
           "\"size\":%zu,\"sha256\":\"%s\",\"base_sha256\":\"%s\","
           "\"target_sha256\":\"%s\",\"target_size\":%zu,"
           "\"start_after\":true,\"autostart\":true},"
          "{\"id\":\"fw\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
           "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}"
        "]}",
        delta_pex.len, hd, hb, ht, sizeof new_pex,
        fw.len, hfw);
    uint8_t msha[32], msig[64];
    sha256(m, (size_t)ml, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", m, (size_t)ml);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "pex/pebble_ui.h3.pex.btgd", delta_pex.buf, delta_pex.len);
    tar_add_file(&tar, "fw/btgw.bin", fw.buf, fw.len);
    tar_finish(&tar);

    ota_pkg_io_t pio = make_pkg_io(&dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    opts.pex_arch = "h3";
    ota_pkg_t pkg;
    CHECK(ota_pkg_init(&pkg, &pio, &opts) == OTA_PKG_OK, "pex btgd init");
    CHECK(feed_pkg_coop(&pkg, &dev, tar.buf, tar.len, 512, true) == OTA_PKG_OK, "pex btgd feed");
    CHECK(sim_file_exists(&dev, "ota/stage/deltas/0.btgd"),
          "pex btgd delta staged in ota/stage/deltas/0.btgd");
    CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_OK, "pex btgd finish");

    /* Reboot into trial slot, pass ble_ready, cooperatively reconstruct + install PEX! */
    cb_reboot(&dev, true);
    dev.ble_ready = true;
    ota_tbyb_io_t tio = make_tbyb_io(&dev);
    ota_tbyb_t tbyb;
    uint32_t now = 1000;
    CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "pex btgd tbyb init");

    now = 2500;
    int guard = 0;
    while (ota_tbyb_active(&tbyb) && guard++ < 250) {
        now += 50;
        sim_tick_reset(&dev);
        ota_phase_t ph_before = tbyb.state.phase;
        ota_tbyb_poll(&tbyb, now);
        sim_record_tick_max(&dev);
        CHECK(dev.tick_sector_erases <= 1u, "pex btgd tick <= 1 sector erase");
        sim_btstack_poll(&dev, ph_before == OTA_PHASE_INSTALLING_PEX ? 3 : 0);
    }

    CHECK(!ota_tbyb_active(&tbyb) && tbyb.state.phase == OTA_PHASE_COMPLETE, "pex btgd complete");
    CHECK(strcmp(dev.pex_installed_name, "pebble_ui") == 0 &&
          dev.pex_installed_len == sizeof new_pex &&
          memcmp(dev.pex_installed_data, new_pex, sizeof new_pex) == 0,
          "pex btgd installed binary matches reconstructed target byte-for-byte");
    CHECK(sim_file_eq_buf(&dev, "pex/pebble_ui.h3.pex", new_pex, sizeof new_pex),
          "pex btgd updated cached base .pex atomically");
    CHECK(!sim_file_exists(&dev, "ota/stage/deltas/0.btgd"),
          "pex btgd unlinked staged ota/stage/deltas/0.btgd immediately");
    CHECK(dev.pex_started && dev.pex_autostart && dev.pex_ticks == 4u,
          "pex btgd cooperative 4 sectors + start_after/autostart");
    CHECK(dev.btstack_polls_pex >= 8u, "pex btgd BTstack interleaved during patch + install");
    CHECK(dev.max_erases_per_tick <= 1u, "pex btgd global max <= 1 sector erase per tick");

    free(delta_pex.buf);
    free(fw.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Helper: Stage FW + cfg_put + pre_confirm coproc_flash + post_confirm asset
 * ============================================================================ */
static void install_coproc_trial_package(sim_dev_t *dev, const char *tbyb_json,
                                         const char *pkg_id, const char *coproc_target) {
    sim_init(dev);
    dev->coproc_wire_hooks = true;
    dev->coproc_flash_ticks_needed = 3;
    dev->coproc_rb_ticks_needed = 3;
    dev->coproc_flash_outcome = OTA_COPROC_VERIFIED;
    dev->coproc_rb_outcome = OTA_COPROC_ROLLED_BACK;

    fill_pattern(dev->slot[0], 8192, 0x01);
    dev->slot_len[0] = 8192;
    sim_put_file(dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}", 20);
    sim_put_file(dev, "web/index.html.gz", "OLD_WEB", 7);

    const char *new_wifi = "{\"ssid\":\"TrialNet\"}";
    const char *new_wg   = "{\"endpoint\":\"198.51.100.2:51820\"}";
    const char *new_web  = "NEW_WEB_POST";
    uint8_t c6_img[2048];
    fill_pattern(c6_img, sizeof c6_img, 0x91);
    buf_t fw = {0};
    build_signed_fw(&fw, 8192, 0x79);

    char hw[65], hwg[65], hweb[65], hc6[65], hfw[65];
    sha256_hex(new_wifi, strlen(new_wifi), hw);
    sha256_hex(new_wg, strlen(new_wg), hwg);
    sha256_hex(new_web, strlen(new_web), hweb);
    sha256_hex(c6_img, sizeof c6_img, hc6);
    sha256_hex(fw.buf, fw.len, hfw);

    char tgt_kv[48] = "";
    if (coproc_target && coproc_target[0]) {
        snprintf(tgt_kv, sizeof tgt_kv, "\"target\":\"%s\",", coproc_target);
    }

    /* Omit "phase" on coproc_flash to verify it defaults to "pre_confirm"! */
    char m[2048];
    int ml = snprintf(
        m, sizeof m,
        "{\"schema\":\"btgw.ota.v1\",\"pkg_id\":\"%s\",\"version\":\"2.0.90\","
        "\"tbyb\":%s,"
        "\"steps\":["
          "{\"id\":\"c1\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wifi.json\",\"dst\":\"cfg/wifi.json\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"c2\",\"phase\":\"pre_reboot\",\"op\":\"cfg_put\","
           "\"file\":\"cfg/wireguard.json\",\"dst\":\"cfg/wireguard.json\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"w1\",\"phase\":\"post_confirm\",\"op\":\"file_put\","
           "\"file\":\"assets/index.html.gz\",\"dst\":\"web/index.html.gz\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"rf1\",\"op\":\"coproc_flash\",%s"
           "\"file\":\"coproc/rf.bin.z\",\"encoding\":\"zlib\",\"size\":%zu,\"sha256\":\"%s\"},"
          "{\"id\":\"f1\",\"phase\":\"flash_slot\",\"op\":\"fw_flash\","
           "\"file\":\"fw/btgw.bin\",\"size\":%zu,\"sha256\":\"%s\"}"
        "]}",
        pkg_id, tbyb_json,
        strlen(new_wifi), hw,
        strlen(new_wg), hwg,
        strlen(new_web), hweb,
        tgt_kv, sizeof c6_img, hc6,
        fw.len, hfw);

    uint8_t msha[32], msig[64];
    sha256(m, (size_t)ml, msha);
    mock_ecdsa_sign(msha, msig);

    buf_t tar = {0};
    tar_add_file(&tar, "manifest.json", m, (size_t)ml);
    tar_add_file(&tar, "manifest.sig", msig, 64);
    tar_add_file(&tar, "cfg/wifi.json", new_wifi, strlen(new_wifi));
    tar_add_file(&tar, "cfg/wireguard.json", new_wg, strlen(new_wg));
    tar_add_file(&tar, "assets/index.html.gz", new_web, strlen(new_web));
    tar_add_file(&tar, "coproc/rf.bin.z", c6_img, sizeof c6_img);
    tar_add_file(&tar, "fw/btgw.bin", fw.buf, fw.len);
    tar_finish(&tar);

    ota_pkg_io_t pio = make_pkg_io(dev);
    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    ota_pkg_t pkg;
    CHECK(ota_pkg_init(&pkg, &pio, &opts) == OTA_PKG_OK, "coproc trial init");
    CHECK(ota_pkg_feed(&pkg, tar.buf, tar.len) == OTA_PKG_OK, "coproc trial feed");
    CHECK(pkg.manifest.steps[3].phase == OTA_STEP_PHASE_PRE_CONFIRM,
          "coproc_flash defaults to OTA_STEP_PHASE_PRE_CONFIRM");
    CHECK(ota_pkg_finish(&pkg, NULL) == OTA_PKG_OK, "coproc trial finish");

    free(fw.buf);
    free(tar.buf);
}

/* ============================================================================
 *  Test 11: Pre-Confirm RF Co-Processor Flash & All 3 Coordinated Rollback Cases
 * ============================================================================ */
static void test_pre_confirm_coproc_and_rollback(void) {
    /* 11a: Happy path (TBYB trial -> flashing_coproc -> probing_tbyb -> ota_buy + coproc_confirm -> complete)
     * Also verifies C6 flash duration (e.g. 50s > 30s TBYB timeout) does NOT eat into TBYB window! */
    {
        sim_dev_t dev;
        install_coproc_trial_package(
            &dev,
            "{\"mode\":\"auto\",\"timeout_s\":30,\"min_uptime_s\":2,"
            "\"revert_configs_on_fail\":true,"
            "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"},{\"type\":\"c6_ready\"}]}",
            "coproc-happy", "esp32c6");
        CHECK(sim_file_exists(&dev, "fw/c6/pending.bin.z"), "esp32c6 staged to fw/c6/pending.bin.z");

        cb_reboot(&dev, true);
        dev.uplink_ready = true;
        dev.c6_ready = true;

        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "11a tbyb init");
        CHECK(tbyb.state.phase == OTA_PHASE_TRIAL_BOOT, "11a trial_boot");

        /* Tick 1: TRIAL_BOOT -> FLASHING_COPROC */
        now += 100;
        ota_tbyb_poll(&tbyb, now);
        CHECK(tbyb.state.phase == OTA_PHASE_FLASHING_COPROC, "11a entered flashing_coproc pre-confirm");
        CHECK(dev.buy_calls == 0, "11a ota_buy NOT called before coproc flash");

        /* Tick 2: promotes fw/c6/pending.bin.z -> fw/c6/update.bin.z and starts flasher with hold_confirm=true */
        now += 100;
        ota_tbyb_poll(&tbyb, now);
        CHECK(sim_file_exists(&dev, "fw/c6/update.bin.z"), "11a promoted to fw/c6/update.bin.z");
        CHECK(dev.coproc_flash_starts == 1 && dev.coproc_last_hold_confirm &&
              dev.coproc_last_target == OTA_COPROC_ESP32C6,
              "11a coproc_flash_start(ESP32C6, hold_confirm=true)");

        /* Simulate 50 seconds elapsing during C6 flash (> 30s TBYB timeout!): must NOT time out TBYB! */
        now += 20000;
        ota_tbyb_poll(&tbyb, now); /* tick 1/3 -> RUNNING */
        CHECK(tbyb.state.phase == OTA_PHASE_FLASHING_COPROC, "11a still flashing_coproc (1/3)");
        now += 20000;
        ota_tbyb_poll(&tbyb, now); /* tick 2/3 -> RUNNING */
        CHECK(tbyb.state.phase == OTA_PHASE_FLASHING_COPROC, "11a still flashing_coproc (2/3)");
        now += 10000;
        ota_tbyb_poll(&tbyb, now); /* tick 3/3 -> VERIFIED -> PROBING_TBYB (start_ms reset!) */

        CHECK(tbyb.state.phase == OTA_PHASE_PROBING_TBYB, "11a advanced to probing_tbyb after C6 verified");
        CHECK(tbyb.state.coproc_flashed && dev.buy_calls == 0 && dev.coproc_confirm_calls == 0,
              "11a coproc_flashed=true, still awaiting TBYB gates before buy+confirm");

        /* Now advance past 2s min_uptime_s -> ota_buy() + coproc_confirm() -> post_confirm -> complete! */
        now += 2500;
        int guard = 0;
        while (ota_tbyb_active(&tbyb) && guard++ < 50) {
            now += 100;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(!ota_tbyb_active(&tbyb) && tbyb.state.phase == OTA_PHASE_COMPLETE, "11a complete");
        CHECK(dev.buy_calls == 1 && dev.coproc_confirm_calls == 1,
              "11a called both ota_buy() and coproc_confirm()");
        CHECK(dev.coproc_rollback_starts == 0, "11a zero rollback calls on happy path");
        CHECK(sim_file_eq_str(&dev, "web/index.html.gz", "NEW_WEB_POST"),
              "11a post_confirm asset applied after buy");
        CHECK(sim_has_event(&dev, "ota.progress", "\"phase\":\"flashing_coproc\""),
              "11a emitted flashing_coproc progress");
        CHECK(sim_has_event(&dev, "ota.done", "\"ok\":true"), "11a emitted ota.done ok:true");
    }

    /* 11b: Case 1 — coproc flash/health fails -> esp_flasher auto-rolled back -> restore configs & reboot RP2350 */
    {
        sim_dev_t dev;
        install_coproc_trial_package(
            &dev,
            "{\"mode\":\"auto\",\"timeout_s\":30,\"min_uptime_s\":2,"
            "\"revert_configs_on_fail\":true,"
            "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"}]}",
            "coproc-fail-c1", "esp32c6");
        dev.coproc_flash_outcome = OTA_COPROC_ROLLED_BACK;
        snprintf(dev.coproc_err, sizeof dev.coproc_err, "health_timeout");

        cb_reboot(&dev, true);
        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "11b init");

        int guard = 0;
        while (ota_tbyb_active(&tbyb) && guard++ < 20) {
            now += 200;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(!ota_tbyb_active(&tbyb) && tbyb.state.phase == OTA_PHASE_REVERTED, "11b reverted on C6 fail");
        CHECK(dev.buy_calls == 0 && dev.coproc_confirm_calls == 0, "11b neither buy nor confirm called");
        CHECK(dev.coproc_rollback_starts == 0, "11b no redundant rollback_start (esp_flasher already reverted)");
        CHECK(dev.reboot_calls == 2 && !dev.last_reboot_flash_update && dev.active_slot == 0,
              "11b RP2350 rebooted back to slot 0");
        CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}"),
              "11b original cfg/wifi.json restored");
        CHECK(!sim_file_exists(&dev, "cfg/wireguard.json"), "11b new cfg/wireguard.json deleted");
    }

    /* 11c: Case 2 — C6 flash succeeds (hold_confirm), THEN TBYB times out -> rolling_back_coproc ->
     * C6 rolls back -> configs restored -> RP2350 reboots to slot 0! */
    {
        sim_dev_t dev;
        install_coproc_trial_package(
            &dev,
            "{\"mode\":\"auto\",\"timeout_s\":20,\"min_uptime_s\":2,"
            "\"revert_configs_on_fail\":true,"
            "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"}]}",
            "coproc-fail-c2", "esp32c6");
        cb_reboot(&dev, true);
        dev.uplink_ready = false; /* TBYB uplink gate never comes up */

        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "11c init");

        /* Run until PROBING_TBYB (C6 flashed and verified) */
        int guard = 0;
        while (tbyb.state.phase != OTA_PHASE_PROBING_TBYB && guard++ < 20) {
            now += 200;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(tbyb.state.phase == OTA_PHASE_PROBING_TBYB && tbyb.state.coproc_flashed,
              "11c reached probing_tbyb with coproc_flashed=true");

        /* Expire TBYB 20s timeout -> MUST enter rolling_back_coproc BEFORE rebooting RP2350! */
        now += 21000;
        ota_tbyb_poll(&tbyb, now);
        CHECK(tbyb.state.phase == OTA_PHASE_ROLLING_BACK_COPROC && ota_tbyb_active(&tbyb),
              "11c entered rolling_back_coproc on TBYB timeout");
        CHECK(dev.coproc_rollback_starts == 1, "11c invoked coproc_rollback_start");
        CHECK(dev.reboot_calls == 1, "11c did NOT reboot RP2350 before C6 rollback finished");

        /* Pump cooperative C6 rollback ticks until complete */
        guard = 0;
        while (ota_tbyb_active(&tbyb) && guard++ < 20) {
            now += 500;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(!ota_tbyb_active(&tbyb) && tbyb.state.phase == OTA_PHASE_REVERTED, "11c reverted after C6 rollback");
        CHECK(dev.buy_calls == 0 && dev.coproc_confirm_calls == 0, "11c not bought/confirmed");
        CHECK(dev.reboot_calls == 2 && !dev.last_reboot_flash_update && dev.active_slot == 0,
              "11c RP2350 rebooted back to slot 0 AFTER C6 rollback");
        CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}"),
              "11c cfg/wifi.json restored after C6 rollback");
        CHECK(!sim_file_exists(&dev, "cfg/wireguard.json"), "11c cfg/wireguard.json deleted");
        CHECK(sim_has_event(&dev, "ota.state", "\"phase\":\"rolling_back_coproc\""),
              "11c emitted rolling_back_coproc state event");
        CHECK(sim_has_event(&dev, "ota.done", "\"ok\":false"), "11c emitted ota.done ok:false");
    }

    /* 11c-2: Case 2 via operator ota_tbyb_abort() */
    {
        sim_dev_t dev;
        install_coproc_trial_package(
            &dev,
            "{\"mode\":\"manual\",\"timeout_s\":60,\"min_uptime_s\":0,"
            "\"manual_channels\":[\"pipe\"]}",
            "coproc-abort-c2", "cyw43439");
        CHECK(sim_file_exists(&dev, "fw/cyw43/pending.bin.z"), "cyw43439 staged to fw/cyw43/pending.bin.z");
        cb_reboot(&dev, true);

        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "11c2 init");
        int guard = 0;
        while (tbyb.state.phase != OTA_PHASE_AWAITING_CONFIRM && guard++ < 20) {
            now += 200;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(tbyb.state.phase == OTA_PHASE_AWAITING_CONFIRM &&
              dev.coproc_last_target == OTA_COPROC_CYW43439,
              "11c2 cyw43439 flashed pre-confirm and awaiting manual confirm");

        CHECK(ota_tbyb_abort(&tbyb, "operator_abort", now) == OTA_TBYB_OK, "11c2 abort ok");
        CHECK(tbyb.state.phase == OTA_PHASE_ROLLING_BACK_COPROC &&
              dev.coproc_rollback_starts == 1 &&
              dev.coproc_last_target == OTA_COPROC_CYW43439,
              "11c2 abort entered rolling_back_coproc for cyw43439");
        guard = 0;
        while (ota_tbyb_active(&tbyb) && guard++ < 20) {
            now += 500;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(tbyb.state.phase == OTA_PHASE_REVERTED && dev.active_slot == 0,
              "11c2 reverted and rebooted to slot 0 after cyw43439 rollback");
    }

    /* 11d: Case 3 — Hard crash / watchdog reset on new RP2350 AFTER C6 flashed (before ota_buy) ->
     * bootrom boots old slot 0 -> ota_tbyb_boot_recover() restores configs + arms rolling_back_coproc ->
     * old slot 0 rolls back C6 -> reverted with NO spurious RP2350 reboot! */
    {
        sim_dev_t dev;
        install_coproc_trial_package(
            &dev,
            "{\"mode\":\"auto\",\"timeout_s\":60,\"min_uptime_s\":5,"
            "\"revert_configs_on_fail\":true,"
            "\"gates\":[{\"type\":\"uplink\",\"interface\":\"wifi\"}]}",
            "coproc-crash-c3", "esp32c6");
        cb_reboot(&dev, true); /* Boot trial slot 1 (reboot_calls == 1) */

        ota_tbyb_io_t tio = make_tbyb_io(&dev);
        ota_tbyb_t tbyb;
        uint32_t now = 1000;
        CHECK(ota_tbyb_init(&tbyb, &tio, now) == OTA_TBYB_OK, "11d trial init");

        int guard = 0;
        while (tbyb.state.phase != OTA_PHASE_PROBING_TBYB && guard++ < 20) {
            now += 200;
            ota_tbyb_poll(&tbyb, now);
        }
        CHECK(tbyb.state.phase == OTA_PHASE_PROBING_TBYB && tbyb.state.coproc_flashed,
              "11d C6 flashed pre-confirm before crash");

        /* HARD CRASH / WATCHDOG RESET -> bootrom boots previous slot 0 (!buy_pending) */
        dev.active_slot = 0;
        dev.buy_pending = false;

        /* Early boot recovery BEFORE wifi_init() / wg_init() */
        int rec = ota_tbyb_boot_recover(&tio);
        CHECK(rec == 1, "11d boot_recover detected crash after C6 flash");
        CHECK(sim_file_eq_str(&dev, "cfg/wifi.json", "{\"ssid\":\"KnownGood\"}"),
              "11d boot_recover restored cfg/wifi.json immediately");
        CHECK(!sim_file_exists(&dev, "cfg/wireguard.json"),
              "11d boot_recover deleted cfg/wireguard.json immediately");

        ota_tbyb_state_t st;
        CHECK(ota_tbyb_state_load(&tio, &st) == OTA_TBYB_OK, "11d reload state.json");
        CHECK(st.phase == OTA_PHASE_ROLLING_BACK_COPROC &&
              st.coproc_rollback_needed && !st.has_fw_flash &&
              st.coproc_target == OTA_COPROC_ESP32C6,
              "11d state.json preserved rolling_back_coproc with has_fw_flash=false");

        /* Second boot_recover call must be a clean no-op */
        CHECK(ota_tbyb_boot_recover(&tio) == 0, "11d second boot_recover is idempotent no-op");

        /* Later in boot on recovered old slot 0: ota_tbyb_init + poll rolls back C6! */
        ota_tbyb_t tbyb_old;
        uint32_t old_now = 500;
        CHECK(ota_tbyb_init(&tbyb_old, &tio, old_now) == OTA_TBYB_OK,
              "11d old slot ota_tbyb_init ok even without ota/manifest.json");
        CHECK(ota_tbyb_active(&tbyb_old) && tbyb_old.state.phase == OTA_PHASE_ROLLING_BACK_COPROC,
              "11d old slot active in rolling_back_coproc");

        guard = 0;
        while (ota_tbyb_active(&tbyb_old) && guard++ < 20) {
            old_now += 500;
            ota_tbyb_poll(&tbyb_old, old_now);
        }
        CHECK(!ota_tbyb_active(&tbyb_old) && tbyb_old.state.phase == OTA_PHASE_REVERTED,
              "11d old slot finished C6 rollback -> reverted");
        CHECK(strcmp(tbyb_old.state.error, "crash_or_watchdog") == 0,
              "11d error preserved as crash_or_watchdog");
        CHECK(dev.coproc_rollback_starts == 1 && dev.coproc_last_target == OTA_COPROC_ESP32C6,
              "11d old slot invoked coproc_rollback_start(ESP32C6)");
        CHECK(dev.reboot_calls == 1 && dev.active_slot == 0,
              "11d ZERO spurious RP2350 reboot (already on previous slot 0!)");
        CHECK(sim_has_event(&dev, "ota.done", "\"ok\":false"), "11d emitted ota.done ok:false");
        CHECK(ota_tbyb_boot_recover(&tio) == 0, "11d boot_recover after reverted is no-op");
    }
}

int main(void) {
    test_mode_b_full_lifecycle();
    test_mode_a_sd_staged();
    test_security_gates();
    test_midstream_truncation();
    test_tbyb_manual_and_hybrid();
    test_tbyb_timeout_rollback();
    test_hard_crash_recovery();
    test_state_roundtrip_and_coop_btgd_fw();
    test_precommit_base_sha256_drift();
    test_pex_btgd_delta();
    test_pre_confirm_coproc_and_rollback();

    int passed = g_checks - g_fails;
    printf("ota_pkg_test: %d/%d checks passed\n", passed, g_checks);
    return g_fails ? 1 : 0;
}
