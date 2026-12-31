/*
 * esp_flasher.pex -- Autonomous high-bitrate PIO UART Espressif ROM SLIP
 * bootloader flasher with SD-card A/B backup and automatic rollback.
 *
 * Bus ops:
 *   esp_flasher.status   -- current state, progress %, active/prev/pending MD5, error
 *   esp_flasher.flash    -- flash any ESP32 image (managed or unmanaged)
 *   esp_flasher.check    -- scan sd:/fw/c6/update.bin(.z) and start managed update
 *   esp_flasher.confirm  -- confirm a "testing" image and promote to active.bin
 *   esp_flasher.rollback -- immediately reflash prev.bin to the ESP32-C6
 *
 * Bus events:
 *   esp_flasher.progress -- throttled {"phase","pct","bytes","total"}
 *   esp_flasher.event    -- lifecycle notifications ("confirmed","rolled_back","failed",...)
 */
#include "pex.h"
#include "esp_flasher.h"
#include "pio_uart.h"
#include "esp_slip.h"
#include "esp_md5.h"

#include <stdint.h>
#ifdef PEX_HOST_SIDE
#include <string.h>
#endif

PEX_WEAK_IMPORT(pex_bus_call);
PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_pio_load);
PEX_WEAK_IMPORT(pex_gpio_claim);

PEX_META_STR("description", "Autonomous PIO UART Espressif ROM SLIP flasher with A/B rollback");

/* ---- Constants ------------------------------------------------------------ */
#define ESP_FL_DEFAULT_ROOT          "sd:/fw/c6"
#define ESP_FL_DEFAULT_BAUD          2000000u
#define ESP_FL_DEFAULT_HEALTH_MS     45000u
#define ESP_FL_HEALTH_SOAK_POLLS     3u
#define ESP_FL_HEALTH_SOAK_MS        3000u
#define ESP_FL_DEFAULT_BOOT_DELAY_MS 500u
#define ESP_FL_TICK_MS               5u
#define ESP_FL_HEALTH_POLL_MS        500u
#define ESP_FL_PROGRESS_THROTTLE_MS  200u
#define ESP_FL_SYNC_MAX_RETRIES      10u
#define ESP_FL_RESYNC_MAX_RETRIES    3u
#define ESP_FL_MAX_PATH              128u
#define ESP_FL_IO_BUF_SZ             4096u
#define ESP_FL_TX_BUF_SZ             (ESP_SLIP_TX_BUF_SIZE(ESP_FLASH_BLOCK_MAX) + 16u)
#define ESP_FL_RX_PKT_SZ             256u

/* ---- Persisted manager state ---------------------------------------------- */
typedef enum {
    MGR_IDLE = 0,
    MGR_FLASHING,
    MGR_TESTING,
    MGR_ROLLING_BACK,
    MGR_ROLLED_BACK,
    MGR_FAILED,
} mgr_state_t;

/* ---- Non-blocking operational state machine ------------------------------- */
typedef enum {
    OP_IDLE = 0,

    /* Boot-time scan & recovery */
    OP_BOOT_WAIT,
    OP_BOOT_MKDIR,
    OP_BOOT_STATE_OPEN,
    OP_BOOT_STATE_READ,
    OP_CHECK_UPDATE_BIN,
    OP_CHECK_UPDATE_Z,
    OP_CHECK_UPDATE_ZLIB,
    OP_CHECK_LFS_BIN,
    OP_CHECK_LFS_Z,
    OP_CHECK_LFS_ZLIB,

    /* Generic async file copy (src -> dst, optional MD5) */
    OP_COPY_OPEN_SRC,
    OP_COPY_OPEN_DST,
    OP_COPY_READ,
    OP_COPY_WRITE,

    /* Generic async rename-over (remove dst, then rename src -> dst) */
    OP_MV_RM_DST,
    OP_MV_RENAME,

    /* Generic async state.json persistence */
    OP_SAVE_STATE_OPEN,
    OP_SAVE_STATE_WRITE,

    /* Managed update preparation */
    OP_UPD_STAT_ACTIVE,
    OP_UPD_BEGIN_FLASH,

    /* Flash engine (PIO UART + ROM SLIP) */
    OP_FL_OPEN_UART,
    OP_FL_BOOT_ENTER_0,
    OP_FL_BOOT_ENTER_1,
    OP_FL_BOOT_ENTER_2,
    OP_FL_TX_PUMP,
    OP_FL_SYNC_SEND,
    OP_FL_SYNC_WAIT,
    OP_FL_SYNC_DRAIN,
    OP_FL_SPI_ATTACH_SEND,
    OP_FL_SPI_ATTACH_WAIT,
    OP_FL_BAUD_SEND,
    OP_FL_BAUD_WAIT,
    OP_FL_BAUD_SETTLE,
    OP_FL_RESYNC_SEND,
    OP_FL_RESYNC_WAIT,
    OP_FL_RESYNC_DRAIN,
    OP_FL_OPEN_IMG,
    OP_FL_BEGIN_SEND,
    OP_FL_BEGIN_WAIT,
    OP_FL_BLK_READ,
    OP_FL_BLK_SEND,
    OP_FL_BLK_WAIT,
    OP_FL_END_SEND,
    OP_FL_END_WAIT,
    OP_FL_MD5_SEND,
    OP_FL_MD5_WAIT,
    OP_FL_RESET_0,
    OP_FL_RESET_1,
    OP_FL_DONE_CLOSE,

    /* Health verification & promotion */
    OP_HEALTH_POLL,
    OP_PROMOTE_RM_LFS,
    OP_PROMOTE_DONE,

    /* Rollback flow */
    OP_RB_STAT_PREV,
    OP_RB_AFTER_FLASH,
    OP_RB_STAT_UPD_BIN,
    OP_RB_STAT_UPD_Z,
    OP_RB_STAT_UPD_ZLIB,
    OP_RB_RM_LFS_BIN,
    OP_RB_RM_LFS_Z,
    OP_RB_RM_LFS_ZLIB,
    OP_RB_RM_LFS_DONE,
    OP_RB_FINALIZE,
} op_step_t;

typedef struct {
    /* Injection hook (preserved across PEX_INIT for host tests) */
    const pio_uart_ops_t *uart_override;
    void                 *uart_ctx;

    /* Configuration */
    char     root_dir[64];
    uint8_t  def_tx;
    uint8_t  def_rx;
    int8_t   def_rst;
    int8_t   def_boot;
    uint32_t def_baud;
    uint32_t def_block_size;
    uint32_t health_timeout_ms;
    uint32_t boot_delay_ms;
    uint8_t  auto_check;
    uint8_t  auto_stop;
    uint8_t  hold_confirm;

    /* Runtime flags */
    int      ops_registered;
    int      task_id;
    int      uart_open;
    int      c6_quiesced;
    uint8_t  boot_scan_done;
    uint8_t  sd_ready;
    uint8_t  lfs_boot_checked;
    uint8_t  sd_wait_tries;

    /* Persistent A/B state (stored in state.json) */
    mgr_state_t mgr_state;
    char        active_md5[33];
    char        prev_md5[33];
    char        pending_md5[33];
    uint32_t    persisted_offset;
    uint32_t    persisted_baud;
    uint32_t    attempts;

    /* Current operation state */
    op_step_t   op;
    uint32_t    wait_until;
    uint32_t    deadline;
    uint32_t    start_ms;
    uint32_t    last_progress_ms;
    char        phase_name[16];
    uint8_t     pct;
    char        last_error[80];
    char        rb_reason[32];

    /* Async FS tracking */
    int            fs_pending;
    int            fs_done;
    int            fs_rc;
    pex_fs_entry_t stat_entry;

    /* Generic copy subroutine state */
    char          copy_src[ESP_FL_MAX_PATH];
    char          copy_dst[ESP_FL_MAX_PATH];
    int           copy_src_fd;
    int           copy_dst_fd;
    uint32_t      copy_chunk_len;
    uint32_t      copy_chunk_off;
    int           copy_hash;
    esp_md5_ctx_t copy_md5;
    char          copy_md5_hex[33];
    op_step_t     copy_ok_next;
    op_step_t     copy_err_next;

    /* Generic rename-over subroutine state */
    char      mv_src[ESP_FL_MAX_PATH];
    char      mv_dst[ESP_FL_MAX_PATH];
    op_step_t mv_done_next;

    /* Generic state.json save subroutine state */
    char      state_json[320];
    uint32_t  state_json_len;
    uint32_t  state_json_off;
    int       state_fd;
    op_step_t save_done_next;

    /* Active flash job parameters & runtime state */
    char           job_path[ESP_FL_MAX_PATH];
    char           update_src_path[ESP_FL_MAX_PATH];
    pio_uart_cfg_t job_uart_cfg;
    uint32_t       job_offset;
    uint32_t       job_target_baud;
    uint32_t       job_try_baud;
    uint32_t       job_active_baud;
    uint32_t       job_block_size;
    uint32_t       job_uncomp_size;
    uint8_t        job_has_expect_md5;
    uint8_t        job_expect_md5[16];
    uint8_t        job_managed;
    uint8_t        job_is_rollback;
    uint8_t        job_use_c6_handoff;
    uint8_t        job_compressed;
    uint8_t        job_has_prev;
    uint8_t        job_from_lfs;

    /* Flash streaming & SLIP state */
    int            img_fd;
    uint32_t       img_size;
    uint32_t       img_done;
    uint32_t       blk_total;
    uint32_t       blk_seq;
    uint32_t       blk_fill;
    uint32_t       blk_want;
    esp_md5_ctx_t  img_md5;
    uint8_t        img_digest[16];
    char           img_md5_hex[33];

    uint32_t       tx_len;
    uint32_t       tx_off;
    op_step_t      tx_after;
    uint8_t        sync_retries;
    uint8_t        sync_drained;
    int            flash_ok;
    char           flash_err[64];

    /* Health check & stability soak state */
    uint32_t       health_start_ms;
    uint32_t       health_next_poll_ms;
    uint32_t       health_first_ok_ms;
    uint32_t       health_last_uptime_ms;
    uint8_t        health_ok_streak;
    uint8_t        health_has_uptime;
    uint8_t        health_verified;

    /* Buffers */
    esp_slip_dec_t slip_dec;
    uint8_t        rx_pkt[ESP_FL_RX_PKT_SZ];
    uint8_t        io_buf[ESP_FL_IO_BUF_SZ];
    uint8_t        tx_buf[ESP_FL_TX_BUF_SZ];
} esp_flasher_app_t;

static esp_flasher_app_t s_app;

void esp_flasher_set_uart_override(const pio_uart_ops_t *ops, void *ctx) {
    s_app.uart_override = ops;
    s_app.uart_ctx = ctx;
}

static const pio_uart_ops_t *active_uart(void) {
    return s_app.uart_override ? s_app.uart_override : &pio_uart_pio_ops;
}

/* ---- String & path helpers (freestanding) --------------------------------- */
static void str_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) { return; }
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0u;
    while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static int ends_with(const char *s, const char *sfx) {
    if (!s || !sfx) { return 0; }
    size_t sl = strlen(s), xl = strlen(sfx);
    return sl >= xl && strcmp(s + sl - xl, sfx) == 0;
}

static int is_compressed_path(const char *path) {
    return ends_with(path, ".z") || ends_with(path, ".zlib");
}

static void build_path(char *out, size_t cap, const char *leaf) {
    pex_snprintf(out, cap, "%s/%s", s_app.root_dir, leaf);
}

static int is_lfs_path(const char *path) {
    return path && path[0] == 'l' && path[1] == 'f' && path[2] == 's' && path[3] == ':';
}

static int is_managed_update_file(const char *path) {
    char p[ESP_FL_MAX_PATH];
    build_path(p, sizeof(p), "update.bin");
    if (strcmp(path, p) == 0) { return 1; }
    build_path(p, sizeof(p), "update.bin.z");
    if (strcmp(path, p) == 0) { return 1; }
    build_path(p, sizeof(p), "update.bin.zlib");
    if (strcmp(path, p) == 0) { return 1; }
    return 0;
}

static const char *mgr_state_str(mgr_state_t st) {
    switch (st) {
    case MGR_IDLE:         return "idle";
    case MGR_FLASHING:     return "flashing";
    case MGR_TESTING:      return "testing";
    case MGR_ROLLING_BACK: return "rolling_back";
    case MGR_ROLLED_BACK:  return "rolled_back";
    case MGR_FAILED:       return "failed";
    default:               return "idle";
    }
}

static mgr_state_t parse_mgr_state(const char *s) {
    if (!s) { return MGR_IDLE; }
    if (strcmp(s, "flashing") == 0)     { return MGR_FLASHING; }
    if (strcmp(s, "testing") == 0)      { return MGR_TESTING; }
    if (strcmp(s, "rolling_back") == 0) { return MGR_ROLLING_BACK; }
    if (strcmp(s, "rolled_back") == 0)  { return MGR_ROLLED_BACK; }
    if (strcmp(s, "failed") == 0)       { return MGR_FAILED; }
    return MGR_IDLE;
}

static int time_reached(uint32_t now, uint32_t target) {
    return (int32_t)(now - target) >= 0;
}

static int is_busy_op(void) {
    return s_app.op != OP_IDLE && s_app.op != OP_BOOT_WAIT && s_app.op != OP_HEALTH_POLL;
}

/* ---- Events & sibling bus handoff ----------------------------------------- */
static void emit_progress(const char *phase, uint8_t pct, uint32_t bytes, uint32_t total, int force) {
    uint32_t now = pex_ms();
    if (!force && (uint32_t)(now - s_app.last_progress_ms) < ESP_FL_PROGRESS_THROTTLE_MS) {
        return;
    }
    s_app.last_progress_ms = now;
    str_copy(s_app.phase_name, sizeof(s_app.phase_name), phase);
    s_app.pct = pct;

    char ev[192];
    pex_jw_t w;
    pex_jw_init(&w, ev, sizeof(ev));
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "phase", phase);
    pex_jw_int(&w, "pct", (int64_t)pct);
    pex_jw_int(&w, "bytes", (int64_t)bytes);
    pex_jw_int(&w, "total", (int64_t)total);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) >= 0) {
        (void)pex_bus_emit("esp_flasher.progress", ev);
    }
}

static void emit_event(const char *ev_name, const char *detail) {
    char ev[288];
    pex_jw_t w;
    pex_jw_init(&w, ev, sizeof(ev));
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "event", ev_name);
    pex_jw_str(&w, "state", mgr_state_str(s_app.mgr_state));
    if (s_app.active_md5[0])  { pex_jw_str(&w, "active_md5", s_app.active_md5); }
    if (s_app.prev_md5[0])    { pex_jw_str(&w, "prev_md5", s_app.prev_md5); }
    if (s_app.pending_md5[0]) { pex_jw_str(&w, "pending_md5", s_app.pending_md5); }
    if (detail && detail[0])  { pex_jw_str(&w, "detail", detail); }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) >= 0) {
        (void)pex_bus_emit("esp_flasher.event", ev);
    }
}

static void c6_quiesce_set(int hold) {
    if (hold && s_app.c6_quiesced) { return; }
    if (!hold && !s_app.c6_quiesced) { return; }
    if (pex_avail(pex_bus_call)) {
        char reply[128];
        (void)pex_bus_call("c6.quiesce", hold ? "{\"hold\":true}" : "{\"hold\":false}",
                           reply, sizeof(reply));
    }
    s_app.c6_quiesced = hold ? 1 : 0;
}

static int c6_health_check_once(uint32_t *uptime_ms_out, int *has_uptime_out) {
    if (uptime_ms_out) { *uptime_ms_out = 0u; }
    if (has_uptime_out) { *has_uptime_out = 0; }
    if (!pex_avail(pex_bus_call)) { return 0; }
    char reply[192];
    int rc = pex_bus_call("c6.health", "{}", reply, sizeof(reply));
    if (rc < 0) { return 0; }
    int ok = 0;
    if (pex_json_bool(reply, "ok", &ok) && ok) {
        int64_t up = 0;
        if (pex_json_int(reply, "uptime_ms", &up) && up >= 0) {
            if (uptime_ms_out) { *uptime_ms_out = (uint32_t)up; }
            if (has_uptime_out) { *has_uptime_out = 1; }
        }
        return 1;
    }
    return 0;
}

/* ---- Async / Sync FS adapter (zero recursion!) ---------------------------- */
static void fs_cb(void *arg, int rc) {
    (void)arg;
    s_app.fs_pending = 0;
    s_app.fs_done = 1;
    s_app.fs_rc = rc;
}

static void fs_kick(int rc) {
    if (rc == PEX_EPENDING) {
        s_app.fs_pending = 1;
        s_app.fs_done = 0;
        return;
    }
    s_app.fs_pending = 0;
    s_app.fs_done = 1;
    s_app.fs_rc = rc;
}

static int fs_take_result(int *rc_out) {
    if (s_app.fs_pending || !s_app.fs_done) { return 0; }
    s_app.fs_done = 0;
    if (rc_out) { *rc_out = s_app.fs_rc; }
    return 1;
}

static void close_fd(int *fd) {
    if (*fd >= 0) {
        (void)pex_fs_close(*fd);
        *fd = -1;
    }
}

static void uart_close_safe(void) {
    if (s_app.uart_open) {
        active_uart()->close(s_app.uart_ctx);
        s_app.uart_open = 0;
    }
}

/* ---- Subroutine starters -------------------------------------------------- */
static void begin_save_state(op_step_t next_step) {
    pex_jw_t w;
    pex_jw_init(&w, s_app.state_json, sizeof(s_app.state_json));
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "state", mgr_state_str(s_app.mgr_state));
    pex_jw_str(&w, "active_md5", s_app.active_md5);
    pex_jw_str(&w, "prev_md5", s_app.prev_md5);
    pex_jw_str(&w, "pending_md5", s_app.pending_md5);
    pex_jw_int(&w, "offset", (int64_t)s_app.persisted_offset);
    pex_jw_int(&w, "baud", (int64_t)s_app.persisted_baud);
    pex_jw_int(&w, "attempts", (int64_t)s_app.attempts);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    if (n <= 0) {
        s_app.op = next_step;
        return;
    }
    s_app.state_json_len = (uint32_t)n;
    s_app.state_json_off = 0u;
    s_app.save_done_next = next_step;
    close_fd(&s_app.state_fd);

    char path[ESP_FL_MAX_PATH];
    build_path(path, sizeof(path), "state.json");
    s_app.op = OP_SAVE_STATE_OPEN;
    fs_kick(pex_fs_open(path, PEX_FS_WRITE, fs_cb, NULL));
}

static void begin_copy(const char *src, const char *dst, int hash_md5,
                       op_step_t ok_next, op_step_t err_next) {
    str_copy(s_app.copy_src, sizeof(s_app.copy_src), src);
    str_copy(s_app.copy_dst, sizeof(s_app.copy_dst), dst);
    s_app.copy_hash = hash_md5;
    s_app.copy_md5_hex[0] = '\0';
    if (hash_md5) {
        esp_md5_init(&s_app.copy_md5);
    }
    s_app.copy_ok_next = ok_next;
    s_app.copy_err_next = err_next;
    close_fd(&s_app.copy_src_fd);
    close_fd(&s_app.copy_dst_fd);

    s_app.op = OP_COPY_OPEN_SRC;
    fs_kick(pex_fs_open(s_app.copy_src, PEX_FS_READ, fs_cb, NULL));
}

static void begin_move_over(const char *src, const char *dst, op_step_t done_next) {
    str_copy(s_app.mv_src, sizeof(s_app.mv_src), src);
    str_copy(s_app.mv_dst, sizeof(s_app.mv_dst), dst);
    s_app.mv_done_next = done_next;
    s_app.op = OP_MV_RM_DST;
    fs_kick(pex_fs_remove(s_app.mv_dst, fs_cb, NULL));
}

/* ---- Flash engine helpers ------------------------------------------------- */
static void start_tx(int len, op_step_t after_step) {
    if (len <= 0) {
        s_app.flash_ok = 0;
        str_copy(s_app.flash_err, sizeof(s_app.flash_err), "slip build overflow");
        s_app.op = OP_FL_DONE_CLOSE;
        return;
    }
    s_app.tx_len = (uint32_t)len;
    s_app.tx_off = 0u;
    s_app.tx_after = after_step;
    s_app.op = OP_FL_TX_PUMP;
}

static void flash_fail(const char *msg) {
    s_app.flash_ok = 0;
    str_copy(s_app.flash_err, sizeof(s_app.flash_err), msg ? msg : "flash error");
    str_copy(s_app.last_error, sizeof(s_app.last_error), s_app.flash_err);
    close_fd(&s_app.img_fd);
    s_app.op = s_app.uart_open ? OP_FL_RESET_0 : OP_FL_DONE_CLOSE;
}

/* Poll UART RX bytes and try to extract one matching SLIP response packet.
 * Returns: 1 = matching response in *resp, 0 = still waiting, -1 = ROM error */
static int poll_slip_resp(uint8_t expect_op, esp_slip_resp_t *resp) {
    uint8_t tmp[64];
    int got = active_uart()->read(s_app.uart_ctx, tmp, sizeof(tmp));
    if (got <= 0) { return 0; }

    for (int i = 0; i < got; i++) {
        int flen = esp_slip_dec_feed(&s_app.slip_dec, tmp[i]);
        if (flen <= 0) { continue; }
        esp_slip_resp_t r;
        if (esp_slip_parse_resp(s_app.rx_pkt, (size_t)flen, &r) != 0) {
            continue;
        }
        if (r.op != expect_op) {
            continue;
        }
        if (resp) { *resp = r; }
        if (r.status != 0u) {
            return -1;
        }
        return 1;
    }
    return 0;
}

static uint32_t next_fallback_baud(uint32_t cur) {
    if (cur > 921600u) { return 921600u; }
    if (cur > 460800u) { return 460800u; }
    if (cur > 115200u) { return 115200u; }
    return 0u;
}

static int retry_flash_with_fallback(const char *stage, int rom_err, int prefer_block_first) {
    if (prefer_block_first && s_app.job_block_size > ESP_FLASH_BLOCK_FALLBACK) {
        pex_log(PEX_LOG_WARN, "esp_flasher: %s err=%d @ blk=%u baud=%u, retrying @ blk=%u",
                stage, rom_err, (unsigned)s_app.job_block_size,
                (unsigned)s_app.job_active_baud, (unsigned)ESP_FLASH_BLOCK_FALLBACK);
        close_fd(&s_app.img_fd);
        s_app.job_block_size = ESP_FLASH_BLOCK_FALLBACK;
        (void)active_uart()->set_baud(s_app.uart_ctx, 115200u);
        s_app.job_active_baud = 115200u;
        s_app.op = OP_FL_BOOT_ENTER_0;
        return 1;
    }
    uint32_t fb = next_fallback_baud(s_app.job_active_baud);
    if (fb > 0u) {
        pex_log(PEX_LOG_WARN, "esp_flasher: %s err=%d @ %u baud (blk=%u), retrying @ %u",
                stage, rom_err, (unsigned)s_app.job_active_baud,
                (unsigned)s_app.job_block_size, (unsigned)fb);
        close_fd(&s_app.img_fd);
        s_app.job_try_baud = fb;
        (void)active_uart()->set_baud(s_app.uart_ctx, 115200u);
        s_app.job_active_baud = 115200u;
        s_app.op = OP_FL_BOOT_ENTER_0;
        return 1;
    }
    if (s_app.job_block_size > ESP_FLASH_BLOCK_FALLBACK) {
        pex_log(PEX_LOG_WARN, "esp_flasher: %s err=%d @ 115200 blk=%u, retrying @ blk=%u",
                stage, rom_err, (unsigned)s_app.job_block_size,
                (unsigned)ESP_FLASH_BLOCK_FALLBACK);
        close_fd(&s_app.img_fd);
        s_app.job_block_size = ESP_FLASH_BLOCK_FALLBACK;
        (void)active_uart()->set_baud(s_app.uart_ctx, 115200u);
        s_app.job_active_baud = 115200u;
        s_app.op = OP_FL_BOOT_ENTER_0;
        return 1;
    }
    return 0;
}

static void begin_flash_engine(const char *path, uint32_t offset, uint32_t baud,
                               const pio_uart_cfg_t *ucfg, uint32_t blk_sz,
                               int managed, int is_rollback, int use_c6_handoff) {
    str_copy(s_app.job_path, sizeof(s_app.job_path), path);
    s_app.job_offset         = offset;
    s_app.job_target_baud    = baud ? baud : ESP_FL_DEFAULT_BAUD;
    s_app.job_try_baud       = s_app.job_target_baud;
    s_app.job_active_baud    = 115200u;
    s_app.job_uart_cfg       = *ucfg;
    s_app.job_uart_cfg.baud  = 115200u; /* ROM always boots at 115200 */
    s_app.job_block_size     = (blk_sz >= 256u && blk_sz <= ESP_FLASH_BLOCK_MAX)
                                   ? blk_sz : s_app.def_block_size;
    s_app.job_managed        = (uint8_t)(managed != 0);
    s_app.job_is_rollback    = (uint8_t)(is_rollback != 0);
    s_app.job_use_c6_handoff = (uint8_t)(use_c6_handoff != 0);
    s_app.job_compressed     = (uint8_t)is_compressed_path(path);

    close_fd(&s_app.img_fd);
    s_app.img_size      = 0u;
    s_app.img_done      = 0u;
    s_app.blk_total     = 0u;
    s_app.blk_seq       = 0u;
    s_app.blk_fill      = 0u;
    s_app.blk_want      = 0u;
    s_app.img_md5_hex[0] = '\0';
    s_app.flash_ok      = 0;
    s_app.flash_err[0]  = '\0';
    s_app.start_ms      = pex_ms();
    s_app.last_progress_ms = 0u;
    esp_slip_dec_init(&s_app.slip_dec, s_app.rx_pkt, sizeof(s_app.rx_pkt));

    s_app.op = OP_FL_OPEN_UART;
}

static void start_rollback(const char *reason) {
    str_copy(s_app.rb_reason, sizeof(s_app.rb_reason), reason ? reason : "rollback");
    str_copy(s_app.last_error, sizeof(s_app.last_error), s_app.rb_reason);
    s_app.job_uncomp_size = 0u;
    s_app.job_has_expect_md5 = 0u;
    s_app.health_verified = 0u;
    s_app.mgr_state = MGR_ROLLING_BACK;
    emit_progress("rollback", 0u, 0u, 0u, 1);
    emit_event("rolling_back", s_app.rb_reason);

    char prev_path[ESP_FL_MAX_PATH];
    build_path(prev_path, sizeof(prev_path), "prev.bin");
    s_app.op = OP_RB_STAT_PREV;
    fs_kick(pex_fs_stat(prev_path, &s_app.stat_entry, fs_cb, NULL));
}

static void start_managed_update(const char *src_path, uint32_t offset, uint32_t baud,
                                 const pio_uart_cfg_t *ucfg, uint32_t blk_sz) {
    str_copy(s_app.update_src_path, sizeof(s_app.update_src_path), src_path);
    str_copy(s_app.job_path, sizeof(s_app.job_path), src_path);
    s_app.job_offset         = offset;
    s_app.job_target_baud    = baud ? baud : s_app.def_baud;
    s_app.job_uart_cfg       = *ucfg;
    s_app.job_block_size     = blk_sz ? blk_sz : s_app.def_block_size;
    s_app.job_managed        = 1u;
    s_app.job_is_rollback    = 0u;
    s_app.job_use_c6_handoff = 1u;
    s_app.job_has_prev       = 0u;
    s_app.job_from_lfs       = (uint8_t)is_lfs_path(src_path);
    s_app.job_uncomp_size    = 0u;
    s_app.job_has_expect_md5 = 0u;
    s_app.last_error[0]      = '\0';

    s_app.persisted_offset = offset;
    s_app.persisted_baud   = s_app.job_target_baud;
    s_app.attempts++;

    /* Check if active.bin exists so we can back it up to prev.bin first */
    char active_path[ESP_FL_MAX_PATH];
    build_path(active_path, sizeof(active_path), "active.bin");
    s_app.op = OP_UPD_STAT_ACTIVE;
    fs_kick(pex_fs_stat(active_path, &s_app.stat_entry, fs_cb, NULL));
}

static void start_promote(void) {
    s_app.health_verified = 0u;
    char active_path[ESP_FL_MAX_PATH];
    build_path(active_path, sizeof(active_path), "active.bin");

    if (s_app.job_from_lfs) {
        if (s_app.sd_ready) {
            begin_copy(s_app.update_src_path, active_path, 0, OP_PROMOTE_RM_LFS, OP_PROMOTE_RM_LFS);
        } else {
            s_app.op = OP_PROMOTE_RM_LFS;
            fs_kick(pex_fs_remove(s_app.update_src_path, fs_cb, NULL));
        }
    } else if (s_app.update_src_path[0] && is_managed_update_file(s_app.update_src_path)) {
        begin_move_over(s_app.update_src_path, active_path, OP_PROMOTE_DONE);
    } else if (s_app.update_src_path[0] && strcmp(s_app.update_src_path, active_path) != 0) {
        begin_copy(s_app.update_src_path, active_path, 0, OP_PROMOTE_DONE, OP_PROMOTE_DONE);
    } else {
        s_app.op = OP_PROMOTE_DONE;
    }
}

static void handle_flash_finished(void) {
    if (s_app.job_is_rollback) {
        c6_quiesce_set(0);
        if (!s_app.flash_ok) {
            s_app.mgr_state = MGR_FAILED;
            str_copy(s_app.last_error, sizeof(s_app.last_error),
                     s_app.flash_err[0] ? s_app.flash_err : "rollback flash failed");
            /* Still quarantine bad update.bin (SD and LFS) so we never boot-loop. */
            s_app.op = OP_RB_AFTER_FLASH;
            return;
        }
        /* Rollback flash + MD5 succeeded; move any bad update.bin -> failed.bin */
        str_copy(s_app.active_md5, sizeof(s_app.active_md5), s_app.img_md5_hex);
        s_app.pending_md5[0] = '\0';
        s_app.mgr_state = MGR_ROLLED_BACK;
        s_app.op = OP_RB_AFTER_FLASH;
        return;
    }

    if (!s_app.flash_ok) {
        if (s_app.job_managed && s_app.job_has_prev) {
            start_rollback(s_app.flash_err[0] ? s_app.flash_err : "flash failed");
            return;
        }
        c6_quiesce_set(0);
        if (s_app.job_managed) {
            s_app.mgr_state = MGR_FAILED;
            begin_save_state(OP_IDLE);
        } else {
            s_app.op = OP_IDLE;
        }
        emit_event("failed", s_app.flash_err);
        return;
    }

    /* Flash + MD5 succeeded! Release C6 quiesce so co-processor boots & runs */
    c6_quiesce_set(0);

    if (!s_app.job_managed) {
        emit_event("done", s_app.img_md5_hex);
        s_app.op = OP_IDLE;
        return;
    }

    /* Managed update: persist "testing" and poll c6.health up to health_timeout_ms */
    str_copy(s_app.pending_md5, sizeof(s_app.pending_md5), s_app.img_md5_hex);
    s_app.mgr_state = MGR_TESTING;
    s_app.health_start_ms = pex_ms();
    s_app.health_next_poll_ms = s_app.health_start_ms + 50u;
    s_app.health_first_ok_ms = 0u;
    s_app.health_last_uptime_ms = 0u;
    s_app.health_ok_streak = 0u;
    s_app.health_has_uptime = 0u;
    s_app.health_verified = 0u;
    emit_progress("verify", 0u, 0u, s_app.health_timeout_ms, 1);
    begin_save_state(OP_HEALTH_POLL);
}

/* ---- Single step of the cooperative state machine ------------------------- */
static int step_once(void) {
    uint32_t now = pex_ms();
    int rc = 0;

    if (s_app.fs_pending) {
        return 0; /* waiting on async SD callback */
    }

    switch (s_app.op) {
    case OP_IDLE:
        return 0;

    /* ---- Boot-time check & crash recovery --------------------------------- */
    case OP_BOOT_WAIT:
        if (!time_reached(now, s_app.wait_until)) { return 0; }
        {
            pex_fs_media_t m;
            memset(&m, 0, sizeof(m));
            int sd_ok = (pex_fs_media(&m) == PEX_OK && strcmp(m.sd_state, "ok") == 0);
            s_app.sd_ready = (uint8_t)sd_ok;
            if (!sd_ok) {
                if (s_app.auto_check && !s_app.lfs_boot_checked) {
                    s_app.lfs_boot_checked = 1u;
                    s_app.op = OP_CHECK_LFS_BIN;
                    fs_kick(pex_fs_stat("lfs:/fw/c6/update.bin", &s_app.stat_entry, fs_cb, NULL));
                    return 1;
                }
                if (s_app.auto_stop && ++s_app.sd_wait_tries >= 5u) {
                    s_app.boot_scan_done = 1u;
                    s_app.op = OP_IDLE;
                    return 0;
                }
                s_app.wait_until = now + 1000u;
                return 0;
            }
        }
        s_app.op = OP_BOOT_MKDIR;
        fs_kick(pex_fs_mkdir(s_app.root_dir, fs_cb, NULL));
        return 1;

    case OP_BOOT_MKDIR:
        if (!fs_take_result(&rc)) { return 0; }
        /* PEX_OK or PEX_EEXIST are both fine; try reading state.json */
        {
            char st_path[ESP_FL_MAX_PATH];
            build_path(st_path, sizeof(st_path), "state.json");
            s_app.op = OP_BOOT_STATE_OPEN;
            fs_kick(pex_fs_open(st_path, PEX_FS_READ, fs_cb, NULL));
        }
        return 1;

    case OP_BOOT_STATE_OPEN:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc < 0) {
            /* No state.json yet: fresh install */
            s_app.boot_scan_done = 1u;
            if (s_app.auto_check) {
                char upd[ESP_FL_MAX_PATH];
                build_path(upd, sizeof(upd), "update.bin");
                s_app.op = OP_CHECK_UPDATE_BIN;
                fs_kick(pex_fs_stat(upd, &s_app.stat_entry, fs_cb, NULL));
            } else {
                s_app.op = OP_IDLE;
            }
            return 1;
        }
        s_app.state_fd = rc;
        s_app.op = OP_BOOT_STATE_READ;
        fs_kick(pex_fs_read(s_app.state_fd, s_app.io_buf, sizeof(s_app.state_json) - 1u, fs_cb, NULL));
        return 1;

    case OP_BOOT_STATE_READ:
        if (!fs_take_result(&rc)) { return 0; }
        close_fd(&s_app.state_fd);
        s_app.boot_scan_done = 1u;
        if (rc > 0) {
            if ((size_t)rc >= sizeof(s_app.io_buf)) { rc = (int)sizeof(s_app.io_buf) - 1; }
            s_app.io_buf[rc] = '\0';
            const char *js = (const char *)s_app.io_buf;
            char st_str[24] = "";
            if (pex_json_str(js, "state", st_str, sizeof(st_str))) {
                s_app.mgr_state = parse_mgr_state(st_str);
            }
            (void)pex_json_str(js, "active_md5", s_app.active_md5, sizeof(s_app.active_md5));
            (void)pex_json_str(js, "prev_md5", s_app.prev_md5, sizeof(s_app.prev_md5));
            (void)pex_json_str(js, "pending_md5", s_app.pending_md5, sizeof(s_app.pending_md5));
            int64_t iv = 0;
            if (pex_json_int(js, "offset", &iv) && iv >= 0) { s_app.persisted_offset = (uint32_t)iv; }
            if (pex_json_int(js, "baud", &iv) && iv >= 9600) { s_app.persisted_baud = (uint32_t)iv; }
            if (pex_json_int(js, "attempts", &iv) && iv >= 0) { s_app.attempts = (uint32_t)iv; }
        }

        /* Boot-time recovery: interrupted "flashing", unconfirmed "testing",
         * or interrupted "rolling_back" all trigger automatic rollback. */
        if (s_app.mgr_state == MGR_FLASHING ||
            s_app.mgr_state == MGR_TESTING ||
            s_app.mgr_state == MGR_ROLLING_BACK) {
            const char *why = (s_app.mgr_state == MGR_FLASHING) ? "interrupted_flashing"
                            : (s_app.mgr_state == MGR_TESTING)  ? "unconfirmed_testing"
                                                                : "interrupted_rollback";
            pex_log(PEX_LOG_WARN, "esp_flasher: boot state='%s', triggering auto rollback",
                    mgr_state_str(s_app.mgr_state));
            emit_event("boot_recovery", why);
            start_rollback("boot_recovery");
            return 1;
        }

        if (s_app.auto_check) {
            char upd[ESP_FL_MAX_PATH];
            build_path(upd, sizeof(upd), "update.bin");
            s_app.op = OP_CHECK_UPDATE_BIN;
            fs_kick(pex_fs_stat(upd, &s_app.stat_entry, fs_cb, NULL));
        } else {
            s_app.op = OP_IDLE;
        }
        return 1;

    case OP_CHECK_UPDATE_BIN:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            char upd[ESP_FL_MAX_PATH];
            build_path(upd, sizeof(upd), "update.bin");
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            start_managed_update(upd, s_app.persisted_offset, s_app.persisted_baud,
                                 &uc, s_app.def_block_size);
            return 1;
        }
        {
            char updz[ESP_FL_MAX_PATH];
            build_path(updz, sizeof(updz), "update.bin.z");
            s_app.op = OP_CHECK_UPDATE_Z;
            fs_kick(pex_fs_stat(updz, &s_app.stat_entry, fs_cb, NULL));
        }
        return 1;

    case OP_CHECK_UPDATE_Z:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            char updz[ESP_FL_MAX_PATH];
            build_path(updz, sizeof(updz), "update.bin.z");
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            start_managed_update(updz, s_app.persisted_offset, s_app.persisted_baud,
                                 &uc, s_app.def_block_size);
            return 1;
        }
        {
            char updzl[ESP_FL_MAX_PATH];
            build_path(updzl, sizeof(updzl), "update.bin.zlib");
            s_app.op = OP_CHECK_UPDATE_ZLIB;
            fs_kick(pex_fs_stat(updzl, &s_app.stat_entry, fs_cb, NULL));
        }
        return 1;

    case OP_CHECK_UPDATE_ZLIB:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            char updzl[ESP_FL_MAX_PATH];
            build_path(updzl, sizeof(updzl), "update.bin.zlib");
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            start_managed_update(updzl, s_app.persisted_offset, s_app.persisted_baud,
                                 &uc, s_app.def_block_size);
            return 1;
        }
        s_app.op = OP_CHECK_LFS_BIN;
        fs_kick(pex_fs_stat("lfs:/fw/c6/update.bin", &s_app.stat_entry, fs_cb, NULL));
        return 1;

    case OP_CHECK_LFS_BIN:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            pex_log(PEX_LOG_INFO, "esp_flasher: bootstrap image found at lfs:/fw/c6/update.bin (%u B)",
                    (unsigned)s_app.stat_entry.size);
            start_managed_update("lfs:/fw/c6/update.bin", s_app.persisted_offset,
                                 s_app.persisted_baud, &uc, s_app.def_block_size);
            return 1;
        }
        s_app.op = OP_CHECK_LFS_Z;
        fs_kick(pex_fs_stat("lfs:/fw/c6/update.bin.z", &s_app.stat_entry, fs_cb, NULL));
        return 1;

    case OP_CHECK_LFS_Z:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            pex_log(PEX_LOG_INFO, "esp_flasher: bootstrap image found at lfs:/fw/c6/update.bin.z (%u B)",
                    (unsigned)s_app.stat_entry.size);
            start_managed_update("lfs:/fw/c6/update.bin.z", s_app.persisted_offset,
                                 s_app.persisted_baud, &uc, s_app.def_block_size);
            return 1;
        }
        s_app.op = OP_CHECK_LFS_ZLIB;
        fs_kick(pex_fs_stat("lfs:/fw/c6/update.bin.zlib", &s_app.stat_entry, fs_cb, NULL));
        return 1;

    case OP_CHECK_LFS_ZLIB:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            pex_log(PEX_LOG_INFO, "esp_flasher: bootstrap image found at lfs:/fw/c6/update.bin.zlib (%u B)",
                    (unsigned)s_app.stat_entry.size);
            start_managed_update("lfs:/fw/c6/update.bin.zlib", s_app.persisted_offset,
                                 s_app.persisted_baud, &uc, s_app.def_block_size);
            return 1;
        }
        if (!s_app.sd_ready && !s_app.boot_scan_done) {
            s_app.wait_until = now + 1000u;
            s_app.op = OP_BOOT_WAIT;
            return 0;
        }
        s_app.op = OP_IDLE;
        return 0;

    /* ---- Generic async file copy subroutine ------------------------------- */
    case OP_COPY_OPEN_SRC:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc < 0) {
            s_app.op = s_app.copy_err_next;
            return 1;
        }
        s_app.copy_src_fd = rc;
        s_app.op = OP_COPY_OPEN_DST;
        fs_kick(pex_fs_open(s_app.copy_dst, PEX_FS_WRITE, fs_cb, NULL));
        return 1;

    case OP_COPY_OPEN_DST:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc < 0) {
            close_fd(&s_app.copy_src_fd);
            s_app.op = s_app.copy_err_next;
            return 1;
        }
        s_app.copy_dst_fd = rc;
        s_app.op = OP_COPY_READ;
        fs_kick(pex_fs_read(s_app.copy_src_fd, s_app.io_buf, sizeof(s_app.io_buf), fs_cb, NULL));
        return 1;

    case OP_COPY_READ:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc < 0) {
            close_fd(&s_app.copy_src_fd);
            close_fd(&s_app.copy_dst_fd);
            s_app.op = s_app.copy_err_next;
            return 1;
        }
        if (rc == 0) {
            close_fd(&s_app.copy_src_fd);
            close_fd(&s_app.copy_dst_fd);
            if (s_app.copy_hash) {
                uint8_t dig[16];
                esp_md5_final(&s_app.copy_md5, dig);
                esp_md5_hex(dig, s_app.copy_md5_hex);
            }
            s_app.op = s_app.copy_ok_next;
            return 1;
        }
        if (s_app.copy_hash) {
            esp_md5_update(&s_app.copy_md5, s_app.io_buf, (size_t)rc);
        }
        s_app.copy_chunk_len = (uint32_t)rc;
        s_app.copy_chunk_off = 0u;
        s_app.op = OP_COPY_WRITE;
        fs_kick(pex_fs_write(s_app.copy_dst_fd, s_app.io_buf, s_app.copy_chunk_len, fs_cb, NULL));
        return 1;

    case OP_COPY_WRITE:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc <= 0) {
            close_fd(&s_app.copy_src_fd);
            close_fd(&s_app.copy_dst_fd);
            s_app.op = s_app.copy_err_next;
            return 1;
        }
        s_app.copy_chunk_off += (uint32_t)rc;
        if (s_app.copy_chunk_off < s_app.copy_chunk_len) {
            fs_kick(pex_fs_write(s_app.copy_dst_fd,
                                 s_app.io_buf + s_app.copy_chunk_off,
                                 s_app.copy_chunk_len - s_app.copy_chunk_off,
                                 fs_cb, NULL));
            return 1;
        }
        s_app.op = OP_COPY_READ;
        fs_kick(pex_fs_read(s_app.copy_src_fd, s_app.io_buf, sizeof(s_app.io_buf), fs_cb, NULL));
        return 1;

    /* ---- Generic async rename-over subroutine ----------------------------- */
    case OP_MV_RM_DST:
        if (!fs_take_result(&rc)) { return 0; }
        /* Ignore PEX_ENOENT when removing destination before rename */
        s_app.op = OP_MV_RENAME;
        fs_kick(pex_fs_rename(s_app.mv_src, s_app.mv_dst, fs_cb, NULL));
        return 1;

    case OP_MV_RENAME:
        if (!fs_take_result(&rc)) { return 0; }
        s_app.op = s_app.mv_done_next;
        return 1;

    /* ---- Generic async state.json writer ---------------------------------- */
    case OP_SAVE_STATE_OPEN:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc < 0) {
            pex_log(PEX_LOG_WARN, "esp_flasher: state.json open failed (%d)", rc);
            s_app.op = s_app.save_done_next;
            return 1;
        }
        s_app.state_fd = rc;
        s_app.op = OP_SAVE_STATE_WRITE;
        fs_kick(pex_fs_write(s_app.state_fd, s_app.state_json, s_app.state_json_len, fs_cb, NULL));
        return 1;

    case OP_SAVE_STATE_WRITE:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc > 0) {
            s_app.state_json_off += (uint32_t)rc;
            if (s_app.state_json_off < s_app.state_json_len) {
                fs_kick(pex_fs_write(s_app.state_fd,
                                     s_app.state_json + s_app.state_json_off,
                                     s_app.state_json_len - s_app.state_json_off,
                                     fs_cb, NULL));
                return 1;
            }
        }
        close_fd(&s_app.state_fd);
        s_app.op = s_app.save_done_next;
        return 1;

    /* ---- Managed update prep: backup active.bin -> prev.bin --------------- */
    case OP_UPD_STAT_ACTIVE:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir && s_app.stat_entry.size > 0u) {
            char active_path[ESP_FL_MAX_PATH];
            char prev_path[ESP_FL_MAX_PATH];
            build_path(active_path, sizeof(active_path), "active.bin");
            build_path(prev_path, sizeof(prev_path), "prev.bin");
            s_app.job_has_prev = 1u;
            begin_copy(active_path, prev_path, 1, OP_UPD_BEGIN_FLASH, OP_UPD_BEGIN_FLASH);
            return 1;
        }
        s_app.job_has_prev = 0u;
        s_app.op = OP_UPD_BEGIN_FLASH;
        return 1;

    case OP_UPD_BEGIN_FLASH:
        if (s_app.copy_md5_hex[0]) {
            str_copy(s_app.prev_md5, sizeof(s_app.prev_md5), s_app.copy_md5_hex);
            if (!s_app.active_md5[0]) {
                str_copy(s_app.active_md5, sizeof(s_app.active_md5), s_app.copy_md5_hex);
            }
            s_app.copy_md5_hex[0] = '\0';
        }
        s_app.mgr_state = MGR_FLASHING;
        begin_save_state(OP_FL_OPEN_UART);
        /* Pre-arm flash engine parameters before save finishes */
        {
            pio_uart_cfg_t uc = s_app.job_uart_cfg;
            begin_flash_engine(s_app.job_path, s_app.job_offset, s_app.job_target_baud,
                               &uc, s_app.job_block_size, 1, 0, 1);
            /* Restore OP_SAVE_STATE_OPEN as current op; save_done_next is OP_FL_OPEN_UART */
            s_app.op = OP_SAVE_STATE_OPEN;
        }
        return 1;

    /* ---- Flash Engine: PIO UART + Espressif ROM SLIP ---------------------- */
    case OP_FL_OPEN_UART:
        if (s_app.job_use_c6_handoff) {
            c6_quiesce_set(1);
        }
        {
            s_app.job_uart_cfg.baud = 115200u;
            int orc = active_uart()->open(s_app.uart_ctx, &s_app.job_uart_cfg);
            if (orc < 0) {
                flash_fail("pio uart open failed");
                return 1;
            }
            s_app.uart_open = 1;
            s_app.job_active_baud = 115200u;
        }
        emit_progress(s_app.job_is_rollback ? "rollback" : "sync", 0u, 0u, 0u, 1);
        s_app.op = OP_FL_BOOT_ENTER_0;
        return 1;

    case OP_FL_BOOT_ENTER_0:
        /* Hold BOOT LOW, assert RESET LOW for 50 ms */
        (void)active_uart()->set_boot(s_app.uart_ctx, 0);
        (void)active_uart()->set_reset(s_app.uart_ctx, 0);
        s_app.wait_until = now + 50u;
        s_app.op = OP_FL_BOOT_ENTER_1;
        return 0;

    case OP_FL_BOOT_ENTER_1:
        if (!time_reached(now, s_app.wait_until)) { return 0; }
        /* Release RESET HIGH while holding BOOT LOW for 50 ms */
        (void)active_uart()->set_reset(s_app.uart_ctx, 1);
        s_app.wait_until = now + 50u;
        s_app.op = OP_FL_BOOT_ENTER_2;
        return 0;

    case OP_FL_BOOT_ENTER_2:
        if (!time_reached(now, s_app.wait_until)) { return 0; }
        /* Release BOOT HIGH, flush ROM boot banner, begin SYNC @ 115200 */
        (void)active_uart()->set_boot(s_app.uart_ctx, 1);
        active_uart()->flush_rx(s_app.uart_ctx);
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.sync_retries = 0u;
        s_app.op = OP_FL_SYNC_SEND;
        return 1;

    case OP_FL_TX_PUMP:
        if (s_app.tx_off < s_app.tx_len) {
            int wrc = active_uart()->write(s_app.uart_ctx,
                                           s_app.tx_buf + s_app.tx_off,
                                           s_app.tx_len - s_app.tx_off);
            if (wrc < 0) {
                flash_fail("uart tx error");
                return 1;
            }
            s_app.tx_off += (uint32_t)wrc;
            if (s_app.tx_off < s_app.tx_len) {
                return 0; /* yield to main loop, continue on next 5 ms tick */
            }
        }
        s_app.op = s_app.tx_after;
        return 1;

    case OP_FL_SYNC_SEND:
        if (s_app.sync_retries >= ESP_FL_SYNC_MAX_RETRIES) {
            flash_fail("rom sync timeout");
            return 1;
        }
        s_app.sync_retries++;
        active_uart()->flush_rx(s_app.uart_ctx);
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 300u;
        start_tx(esp_slip_cmd_sync(s_app.tx_buf, sizeof(s_app.tx_buf)), OP_FL_SYNC_WAIT);
        return 1;

    case OP_FL_SYNC_WAIT: {
        esp_slip_resp_t resp;
        int r = poll_slip_resp(ESP_CMD_SYNC, &resp);
        if (r > 0) {
            s_app.sync_drained = 0u;
            s_app.wait_until = now + 50u;
            s_app.op = OP_FL_SYNC_DRAIN;
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            s_app.op = OP_FL_SYNC_SEND;
            return 1;
        }
        return 0;
    }

    case OP_FL_SYNC_DRAIN: {
        /* Drain the 7 extra SYNC response packets the ROM sends */
        esp_slip_resp_t resp;
        while (s_app.sync_drained < 7u) {
            int r = poll_slip_resp(ESP_CMD_SYNC, &resp);
            if (r > 0) {
                s_app.sync_drained++;
                s_app.wait_until = now + 30u;
                continue;
            }
            break;
        }
        if (s_app.sync_drained >= 7u || time_reached(now, s_app.wait_until)) {
            s_app.op = OP_FL_SPI_ATTACH_SEND;
            return 1;
        }
        return 0;
    }

    case OP_FL_SPI_ATTACH_SEND:
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 1000u;
        start_tx(esp_slip_cmd_spi_attach(s_app.tx_buf, sizeof(s_app.tx_buf)), OP_FL_SPI_ATTACH_WAIT);
        return 1;

    case OP_FL_SPI_ATTACH_WAIT: {
        esp_slip_resp_t resp;
        int r = poll_slip_resp(ESP_CMD_SPI_ATTACH, &resp);
        if (r > 0) {
            s_app.op = (s_app.job_try_baud > 115200u) ? OP_FL_BAUD_SEND : OP_FL_OPEN_IMG;
            return 1;
        }
        if (r < 0) {
            flash_fail("spi_attach rom error");
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            flash_fail("spi_attach timeout");
            return 1;
        }
        return 0;
    }

    case OP_FL_BAUD_SEND:
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 500u;
        start_tx(esp_slip_cmd_change_baud(s_app.job_try_baud, 0u, s_app.tx_buf, sizeof(s_app.tx_buf)),
                 OP_FL_BAUD_WAIT);
        return 1;

    case OP_FL_BAUD_WAIT: {
        esp_slip_resp_t resp;
        int r = poll_slip_resp(ESP_CMD_CHANGE_BAUDRATE, &resp);
        if (r > 0) {
            if (active_uart()->set_baud(s_app.uart_ctx, s_app.job_try_baud) < 0) {
                /* Fallback if local PIO baud switch refused */
                s_app.job_try_baud = next_fallback_baud(s_app.job_try_baud);
                if (s_app.job_try_baud == 0u) { s_app.job_try_baud = 115200u; }
                (void)active_uart()->set_baud(s_app.uart_ctx, 115200u);
                s_app.job_active_baud = 115200u;
                s_app.op = OP_FL_BOOT_ENTER_0;
                return 1;
            }
            s_app.job_active_baud = s_app.job_try_baud;
            active_uart()->flush_rx(s_app.uart_ctx);
            esp_slip_dec_reset(&s_app.slip_dec);
            s_app.wait_until = now + 20u;
            s_app.sync_retries = 0u;
            s_app.op = OP_FL_BAUD_SETTLE;
            return 0;
        }
        if (r < 0 || time_reached(now, s_app.deadline)) {
            uint32_t fb = next_fallback_baud(s_app.job_try_baud);
            if (fb > 0u) {
                s_app.job_try_baud = fb;
                s_app.op = (fb > 115200u) ? OP_FL_BAUD_SEND : OP_FL_OPEN_IMG;
            } else {
                s_app.op = OP_FL_OPEN_IMG;
            }
            return 1;
        }
        return 0;
    }

    case OP_FL_BAUD_SETTLE:
        if (!time_reached(now, s_app.wait_until)) { return 0; }
        s_app.op = OP_FL_RESYNC_SEND;
        return 1;

    case OP_FL_RESYNC_SEND:
        if (s_app.sync_retries >= ESP_FL_RESYNC_MAX_RETRIES) {
            /* High-bitrate re-SYNC failed: fall back to lower baud & re-enter ROM */
            uint32_t fb = next_fallback_baud(s_app.job_try_baud);
            if (fb == 0u) {
                flash_fail("baud resync failed");
                return 1;
            }
            pex_log(PEX_LOG_WARN, "esp_flasher: baud %u resync failed, falling back to %u",
                    (unsigned)s_app.job_try_baud, (unsigned)fb);
            s_app.job_try_baud = fb;
            (void)active_uart()->set_baud(s_app.uart_ctx, 115200u);
            s_app.job_active_baud = 115200u;
            s_app.op = OP_FL_BOOT_ENTER_0;
            return 1;
        }
        s_app.sync_retries++;
        active_uart()->flush_rx(s_app.uart_ctx);
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 250u;
        start_tx(esp_slip_cmd_sync(s_app.tx_buf, sizeof(s_app.tx_buf)), OP_FL_RESYNC_WAIT);
        return 1;

    case OP_FL_RESYNC_WAIT: {
        esp_slip_resp_t resp;
        int r = poll_slip_resp(ESP_CMD_SYNC, &resp);
        if (r > 0) {
            s_app.sync_drained = 0u;
            s_app.wait_until = now + 40u;
            s_app.op = OP_FL_RESYNC_DRAIN;
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            s_app.op = OP_FL_RESYNC_SEND;
            return 1;
        }
        return 0;
    }

    case OP_FL_RESYNC_DRAIN: {
        esp_slip_resp_t resp;
        while (s_app.sync_drained < 7u) {
            int r = poll_slip_resp(ESP_CMD_SYNC, &resp);
            if (r > 0) {
                s_app.sync_drained++;
                s_app.wait_until = now + 20u;
                continue;
            }
            break;
        }
        if (s_app.sync_drained >= 7u || time_reached(now, s_app.wait_until)) {
            s_app.op = OP_FL_OPEN_IMG;
            return 1;
        }
        return 0;
    }

    case OP_FL_OPEN_IMG:
        if (s_app.img_fd < 0 && !s_app.fs_done) {
            fs_kick(pex_fs_open(s_app.job_path, PEX_FS_READ, fs_cb, NULL));
            return 1;
        }
        if (!fs_take_result(&rc)) { return 0; }
        if (rc < 0) {
            flash_fail("image open failed");
            return 1;
        }
        s_app.img_fd = rc;
        {
            int32_t sz = pex_fs_size(s_app.img_fd);
            if (sz <= 0) {
                flash_fail("empty image file");
                return 1;
            }
            s_app.img_size = (uint32_t)sz;
        }
        s_app.img_done = 0u;
        s_app.blk_seq = 0u;
        s_app.blk_total = (s_app.img_size + s_app.job_block_size - 1u) / s_app.job_block_size;
        esp_md5_init(&s_app.img_md5);
        s_app.op = OP_FL_BEGIN_SEND;
        return 1;

    case OP_FL_BEGIN_SEND:
        emit_progress(s_app.job_is_rollback ? "rollback" : "erase", 0u, 0u, s_app.img_size, 1);
        esp_slip_dec_reset(&s_app.slip_dec);
        /* Erase timeout: generous for multi-MB flash (ROM erases up-front) */
        s_app.deadline = now + 30000u;
        {
            int flen;
            if (s_app.job_compressed) {
                uint32_t uncomp = s_app.job_uncomp_size
                                      ? s_app.job_uncomp_size
                                      : (s_app.img_size * 4u);
                flen = esp_slip_cmd_flash_defl_begin(uncomp, s_app.blk_total,
                                                     s_app.job_block_size, s_app.job_offset,
                                                     0u, s_app.tx_buf, sizeof(s_app.tx_buf));
            } else {
                flen = esp_slip_cmd_flash_begin(s_app.img_size, s_app.blk_total,
                                                s_app.job_block_size, s_app.job_offset,
                                                0u, s_app.tx_buf, sizeof(s_app.tx_buf));
            }
            start_tx(flen, OP_FL_BEGIN_WAIT);
        }
        return 1;

    case OP_FL_BEGIN_WAIT: {
        uint8_t expect = s_app.job_compressed ? ESP_CMD_FLASH_DEFL_BEGIN : ESP_CMD_FLASH_BEGIN;
        esp_slip_resp_t resp;
        int r = poll_slip_resp(expect, &resp);
        if (r > 0) {
            s_app.blk_fill = 0u;
            uint32_t rem = s_app.img_size - s_app.img_done;
            s_app.blk_want = (rem > s_app.job_block_size) ? s_app.job_block_size : rem;
            s_app.op = OP_FL_BLK_READ;
            fs_kick(pex_fs_read(s_app.img_fd, s_app.io_buf, s_app.blk_want, fs_cb, NULL));
            return 1;
        }
        if (r < 0) {
            if (retry_flash_with_fallback("flash_begin", (int)resp.err, 1)) {
                return 1;
            }
            flash_fail("flash_begin rom error");
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            if (retry_flash_with_fallback("flash_begin_timeout", -1, 0)) {
                return 1;
            }
            flash_fail("flash_begin timeout");
            return 1;
        }
        return 0;
    }

    case OP_FL_BLK_READ:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc <= 0) {
            flash_fail("image read error");
            return 1;
        }
        s_app.blk_fill += (uint32_t)rc;
        if (s_app.blk_fill < s_app.blk_want) {
            fs_kick(pex_fs_read(s_app.img_fd,
                                s_app.io_buf + s_app.blk_fill,
                                s_app.blk_want - s_app.blk_fill,
                                fs_cb, NULL));
            return 1;
        }
        esp_md5_update(&s_app.img_md5, s_app.io_buf, s_app.blk_fill);
        s_app.op = OP_FL_BLK_SEND;
        return 1;

    case OP_FL_BLK_SEND:
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 3000u;
        {
            int flen;
            if (s_app.job_compressed) {
                flen = esp_slip_cmd_flash_defl_data(s_app.io_buf, s_app.blk_fill,
                                                    s_app.blk_seq, s_app.tx_buf,
                                                    sizeof(s_app.tx_buf));
            } else {
                flen = esp_slip_cmd_flash_data(s_app.io_buf, s_app.blk_fill,
                                               s_app.job_block_size, s_app.blk_seq,
                                               s_app.tx_buf, sizeof(s_app.tx_buf));
            }
            start_tx(flen, OP_FL_BLK_WAIT);
        }
        return 1;

    case OP_FL_BLK_WAIT: {
        uint8_t expect = s_app.job_compressed ? ESP_CMD_FLASH_DEFL_DATA : ESP_CMD_FLASH_DATA;
        esp_slip_resp_t resp;
        int r = poll_slip_resp(expect, &resp);
        if (r > 0) {
            s_app.img_done += s_app.blk_fill;
            s_app.blk_seq++;
            uint8_t pct = (uint8_t)((uint64_t)s_app.img_done * 100ULL / s_app.img_size);
            emit_progress(s_app.job_is_rollback ? "rollback" : "write",
                          pct, s_app.img_done, s_app.img_size,
                          s_app.img_done >= s_app.img_size);
            if (s_app.img_done >= s_app.img_size) {
                close_fd(&s_app.img_fd);
                esp_md5_final(&s_app.img_md5, s_app.img_digest);
                esp_md5_hex(s_app.img_digest, s_app.img_md5_hex);
                s_app.op = OP_FL_END_SEND;
                return 1;
            }
            s_app.blk_fill = 0u;
            uint32_t rem = s_app.img_size - s_app.img_done;
            s_app.blk_want = (rem > s_app.job_block_size) ? s_app.job_block_size : rem;
            s_app.op = OP_FL_BLK_READ;
            fs_kick(pex_fs_read(s_app.img_fd, s_app.io_buf, s_app.blk_want, fs_cb, NULL));
            return 1;
        }
        if (r < 0) {
            if (retry_flash_with_fallback("flash_data", (int)resp.err, s_app.blk_seq == 0u ? 1 : 0)) {
                return 1;
            }
            char msg[64];
            pex_snprintf(msg, sizeof(msg), "flash_data rom error: %s", esp_slip_err_str(resp.err));
            flash_fail(msg);
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            if (retry_flash_with_fallback("flash_data_timeout", -1, s_app.blk_seq == 0u ? 1 : 0)) {
                return 1;
            }
            flash_fail("flash_data timeout");
            return 1;
        }
        return 0;
    }

    case OP_FL_END_SEND:
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 3000u;
        {
            /* stay_in_loader = 1 so we can run SPI_FLASH_MD5 before resetting */
            int flen = s_app.job_compressed
                           ? esp_slip_cmd_flash_defl_end(1u, s_app.tx_buf, sizeof(s_app.tx_buf))
                           : esp_slip_cmd_flash_end(1u, s_app.tx_buf, sizeof(s_app.tx_buf));
            start_tx(flen, OP_FL_END_WAIT);
        }
        return 1;

    case OP_FL_END_WAIT: {
        uint8_t expect = s_app.job_compressed ? ESP_CMD_FLASH_DEFL_END : ESP_CMD_FLASH_END;
        esp_slip_resp_t resp;
        int r = poll_slip_resp(expect, &resp);
        if (r > 0) {
            if (s_app.job_compressed && s_app.job_uncomp_size == 0u) {
                /* Compressed image without known uncompressed size: skip MD5 check */
                s_app.flash_ok = 1;
                s_app.op = OP_FL_RESET_0;
            } else {
                s_app.op = OP_FL_MD5_SEND;
            }
            return 1;
        }
        if (r < 0) {
            /* Some Espressif ROMs (e.g. ESP32-C6 ROM without stub) return an error on
             * FLASH_END(stay_in_loader=1) even after all FLASH_DATA blocks succeeded.
             * Proceed to SPI_FLASH_MD5 verification (or fail if compressed w/o MD5). */
            pex_log(PEX_LOG_WARN, "esp_flasher: flash_end rom err=%u (%s), verifying via SPI_FLASH_MD5",
                    (unsigned)resp.err, esp_slip_err_str(resp.err));
            if (s_app.job_compressed && s_app.job_uncomp_size == 0u) {
                flash_fail("flash_end rom error");
            } else {
                s_app.op = OP_FL_MD5_SEND;
            }
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            flash_fail("flash_end timeout");
            return 1;
        }
        return 0;
    }

    case OP_FL_MD5_SEND: {
        uint32_t md5_len = s_app.job_compressed ? s_app.job_uncomp_size : s_app.img_size;
        emit_progress("md5", 0u, 0u, md5_len, 1);
        esp_slip_dec_reset(&s_app.slip_dec);
        s_app.deadline = now + 3000u;
        start_tx(esp_slip_cmd_spi_flash_md5(s_app.job_offset, md5_len,
                                            s_app.tx_buf, sizeof(s_app.tx_buf)),
                 OP_FL_MD5_WAIT);
        return 1;
    }

    case OP_FL_MD5_WAIT: {
        esp_slip_resp_t resp;
        int r = poll_slip_resp(ESP_CMD_SPI_FLASH_MD5, &resp);
        if (r > 0) {
            uint8_t rom_md5[16];
            if (esp_slip_parse_md5_resp(&resp, rom_md5) != 0) {
                flash_fail("invalid md5 response");
                return 1;
            }
            const uint8_t *want = NULL;
            if (s_app.job_compressed) {
                if (s_app.job_has_expect_md5) { want = s_app.job_expect_md5; }
                esp_md5_hex(rom_md5, s_app.img_md5_hex);
            } else {
                want = s_app.img_digest;
            }
            if (want && memcmp(rom_md5, want, 16u) != 0) {
                flash_fail("md5 mismatch");
                return 1;
            }
            emit_progress("md5", 100u, s_app.img_size, s_app.img_size, 1);
            s_app.flash_ok = 1;
            s_app.op = OP_FL_RESET_0;
            return 1;
        }
        if (r < 0) {
            if (resp.err == 0x05u || resp.err == 0x06u) {
                /* ROM-only bootloader (without stub) does not support SPI_FLASH_MD5:
                 * all FLASH_DATA blocks already passed per-block XOR checksum + ACK. */
                pex_log(PEX_LOG_INFO, "esp_flasher: ROM has no SPI_FLASH_MD5 (err=%u); relying on c6.health",
                        (unsigned)resp.err);
                emit_progress("md5", 100u, s_app.img_size, s_app.img_size, 1);
                s_app.flash_ok = 1;
                s_app.op = OP_FL_RESET_0;
                return 1;
            }
            flash_fail("spi_flash_md5 rom error");
            return 1;
        }
        if (time_reached(now, s_app.deadline)) {
            /* ESP32-C6 ROM ignores unknown opcode 0x13 (SPI_FLASH_MD5 is stub-only). */
            pex_log(PEX_LOG_INFO, "esp_flasher: SPI_FLASH_MD5 unsupported by ROM; relying on c6.health");
            emit_progress("md5", 100u, s_app.img_size, s_app.img_size, 1);
            s_app.flash_ok = 1;
            s_app.op = OP_FL_RESET_0;
            return 1;
        }
        return 0;
    }

    case OP_FL_RESET_0:
        /* Normal boot reset pulse: BOOT HIGH, RESET LOW 50 ms -> HIGH */
        (void)active_uart()->set_boot(s_app.uart_ctx, 1);
        (void)active_uart()->set_reset(s_app.uart_ctx, 0);
        s_app.wait_until = now + 50u;
        s_app.op = OP_FL_RESET_1;
        return 0;

    case OP_FL_RESET_1:
        if (!time_reached(now, s_app.wait_until)) { return 0; }
        (void)active_uart()->set_reset(s_app.uart_ctx, 1);
        s_app.wait_until = now + 50u;
        s_app.op = OP_FL_DONE_CLOSE;
        return 0;

    case OP_FL_DONE_CLOSE:
        /* Always wait out the 50 ms post-RESET strap settle so C6 finishes
         * sampling BOOT=HIGH before pio_uart_close() releases GP23 pull-up. */
        if (s_app.uart_open && !time_reached(now, s_app.wait_until)) { return 0; }
        close_fd(&s_app.img_fd);
        uart_close_safe();
        handle_flash_finished();
        return 1;

    /* ---- Post-flash co-processor health verification ---------------------- */
    case OP_HEALTH_POLL: {
        if (s_app.health_verified) {
            /* Holding in MGR_TESTING ("verified") with state.json == "testing"
             * until host TBYB calls esp_flasher.confirm or esp_flasher.rollback. */
            return 0;
        }
        uint32_t elapsed = (uint32_t)(now - s_app.health_start_ms);
        if (time_reached(now, s_app.health_next_poll_ms)) {
            s_app.health_next_poll_ms = now + ESP_FL_HEALTH_POLL_MS;
            uint32_t up_ms = 0u;
            int has_up = 0;
            if (c6_health_check_once(&up_ms, &has_up)) {
                if (s_app.health_ok_streak == 0u) {
                    s_app.health_ok_streak = 1u;
                    s_app.health_first_ok_ms = now;
                    s_app.health_last_uptime_ms = up_ms;
                    s_app.health_has_uptime = (uint8_t)has_up;
                } else if (has_up && s_app.health_has_uptime && up_ms < s_app.health_last_uptime_ms) {
                    /* Monotonic uptime regressed: C6 reset/crash-looped during soak. */
                    pex_log(PEX_LOG_WARN, "esp_flasher: c6 uptime regressed (%u -> %u ms), resetting soak",
                            (unsigned)s_app.health_last_uptime_ms, (unsigned)up_ms);
                    s_app.health_ok_streak = 1u;
                    s_app.health_first_ok_ms = now;
                    s_app.health_last_uptime_ms = up_ms;
                } else {
                    if (s_app.health_ok_streak < 255u) { s_app.health_ok_streak++; }
                    if (has_up) {
                        s_app.health_last_uptime_ms = up_ms;
                        s_app.health_has_uptime = 1u;
                    }
                }
                uint32_t soak_elapsed = (uint32_t)(now - s_app.health_first_ok_ms);
                if (s_app.health_ok_streak >= ESP_FL_HEALTH_SOAK_POLLS &&
                    soak_elapsed >= ESP_FL_HEALTH_SOAK_MS) {
                    if (s_app.hold_confirm) {
                        s_app.health_verified = 1u;
                        emit_progress("verified", 100u, elapsed, s_app.health_timeout_ms, 1);
                        emit_event("verified", s_app.pending_md5);
                        return 0;
                    }
                    emit_progress("verify", 100u, elapsed, s_app.health_timeout_ms, 1);
                    start_promote();
                    return 1;
                }
            } else {
                s_app.health_ok_streak = 0u;
                s_app.health_first_ok_ms = 0u;
                s_app.health_last_uptime_ms = 0u;
                s_app.health_has_uptime = 0u;
            }
            uint8_t pct = (s_app.health_timeout_ms > 0u)
                              ? (uint8_t)(((uint64_t)elapsed * 100ULL) / s_app.health_timeout_ms)
                              : 100u;
            if (pct > 99u) { pct = 99u; }
            emit_progress("verify", pct, elapsed, s_app.health_timeout_ms, 0);
        }
        if (elapsed >= s_app.health_timeout_ms) {
            pex_log(PEX_LOG_WARN, "esp_flasher: c6.health timeout after %u ms -> rollback",
                    (unsigned)elapsed);
            start_rollback("health_timeout");
            return 1;
        }
        return 0;
    }

    case OP_PROMOTE_RM_LFS:
        if (s_app.sd_ready && !s_app.fs_done && !s_app.fs_pending && s_app.update_src_path[0]) {
            /* Arrived here from begin_copy(lfs -> sd/active.bin); now remove LFS staging file */
            fs_kick(pex_fs_remove(s_app.update_src_path, fs_cb, NULL));
            return 1;
        }
        if (!fs_take_result(&rc)) { return 0; }
        s_app.update_src_path[0] = '\0';
        s_app.job_from_lfs = 0u;
        s_app.op = OP_PROMOTE_DONE;
        return 1;

    case OP_PROMOTE_DONE:
        str_copy(s_app.active_md5, sizeof(s_app.active_md5), s_app.pending_md5);
        s_app.pending_md5[0] = '\0';
        s_app.attempts = 0u;
        s_app.last_error[0] = '\0';
        s_app.mgr_state = MGR_IDLE;
        emit_event("confirmed", s_app.active_md5);
        begin_save_state(OP_IDLE);
        return 1;

    /* ---- Automatic Rollback Flow ------------------------------------------ */
    case OP_RB_STAT_PREV:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc != PEX_OK || s_app.stat_entry.is_dir || s_app.stat_entry.size == 0u) {
            c6_quiesce_set(0);
            s_app.mgr_state = MGR_FAILED;
            str_copy(s_app.last_error, sizeof(s_app.last_error), "prev.bin missing for rollback");
            /* Still quarantine/remove any staged SD or LFS update.bin so we never boot-loop. */
            s_app.op = OP_RB_AFTER_FLASH;
            return 1;
        }
        {
            char prev_path[ESP_FL_MAX_PATH];
            build_path(prev_path, sizeof(prev_path), "prev.bin");
            pio_uart_cfg_t uc = {
                .tx_pin    = s_app.def_tx,
                .rx_pin    = s_app.def_rx,
                .reset_pin = s_app.def_rst,
                .boot_pin  = s_app.def_boot,
                .baud      = 115200u,
            };
            /* Use a conservative baud rate on rollback (<= 460800, with automatic
             * fallback to 115200) so a flaky high-baud link cannot fail rollback. */
            uint32_t rb_baud = s_app.persisted_baud ? s_app.persisted_baud : s_app.def_baud;
            if (rb_baud > 460800u) { rb_baud = 460800u; }
            begin_save_state(OP_FL_OPEN_UART);
            begin_flash_engine(prev_path, s_app.persisted_offset,
                               rb_baud,
                               &uc, s_app.def_block_size, 1, 1, 1);
            s_app.op = OP_SAVE_STATE_OPEN;
        }
        return 1;

    case OP_RB_AFTER_FLASH: {
        char upd[ESP_FL_MAX_PATH];
        build_path(upd, sizeof(upd), "update.bin");
        s_app.op = OP_RB_STAT_UPD_BIN;
        fs_kick(pex_fs_stat(upd, &s_app.stat_entry, fs_cb, NULL));
        return 1;
    }

    case OP_RB_STAT_UPD_BIN:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir) {
            char src[ESP_FL_MAX_PATH], dst[ESP_FL_MAX_PATH];
            build_path(src, sizeof(src), "update.bin");
            build_path(dst, sizeof(dst), "failed.bin");
            begin_move_over(src, dst, OP_RB_RM_LFS_BIN);
            return 1;
        }
        {
            char updz[ESP_FL_MAX_PATH];
            build_path(updz, sizeof(updz), "update.bin.z");
            s_app.op = OP_RB_STAT_UPD_Z;
            fs_kick(pex_fs_stat(updz, &s_app.stat_entry, fs_cb, NULL));
        }
        return 1;

    case OP_RB_STAT_UPD_Z:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir) {
            char src[ESP_FL_MAX_PATH], dst[ESP_FL_MAX_PATH];
            build_path(src, sizeof(src), "update.bin.z");
            build_path(dst, sizeof(dst), "failed.bin");
            begin_move_over(src, dst, OP_RB_RM_LFS_BIN);
            return 1;
        }
        {
            char updzl[ESP_FL_MAX_PATH];
            build_path(updzl, sizeof(updzl), "update.bin.zlib");
            s_app.op = OP_RB_STAT_UPD_ZLIB;
            fs_kick(pex_fs_stat(updzl, &s_app.stat_entry, fs_cb, NULL));
        }
        return 1;

    case OP_RB_STAT_UPD_ZLIB:
        if (!fs_take_result(&rc)) { return 0; }
        if (rc == PEX_OK && !s_app.stat_entry.is_dir) {
            char src[ESP_FL_MAX_PATH], dst[ESP_FL_MAX_PATH];
            build_path(src, sizeof(src), "update.bin.zlib");
            build_path(dst, sizeof(dst), "failed.bin");
            begin_move_over(src, dst, OP_RB_RM_LFS_BIN);
            return 1;
        }
        s_app.op = OP_RB_RM_LFS_BIN;
        return 1;

    case OP_RB_RM_LFS_BIN:
        /* Always remove any LittleFS-staged C6 update (from BTGB bundle / ota.apply)
         * so a bad co-processor image cannot re-trigger on the next boot. */
        s_app.op = OP_RB_RM_LFS_Z;
        fs_kick(pex_fs_remove("lfs:/fw/c6/update.bin", fs_cb, NULL));
        return 1;

    case OP_RB_RM_LFS_Z:
        if (!fs_take_result(&rc)) { return 0; }
        s_app.op = OP_RB_RM_LFS_ZLIB;
        fs_kick(pex_fs_remove("lfs:/fw/c6/update.bin.z", fs_cb, NULL));
        return 1;

    case OP_RB_RM_LFS_ZLIB:
        if (!fs_take_result(&rc)) { return 0; }
        s_app.op = OP_RB_RM_LFS_DONE;
        fs_kick(pex_fs_remove("lfs:/fw/c6/update.bin.zlib", fs_cb, NULL));
        return 1;

    case OP_RB_RM_LFS_DONE:
        if (!fs_take_result(&rc)) { return 0; }
        s_app.op = OP_RB_FINALIZE;
        return 1;

    case OP_RB_FINALIZE:
        if (s_app.mgr_state == MGR_ROLLED_BACK) {
            emit_event("rolled_back", s_app.rb_reason);
        } else {
            emit_event("failed", s_app.last_error);
        }
        begin_save_state(OP_IDLE);
        return 1;
    }

    return 0;
}

static void stop_all(void);

static int tick_cb(void *arg) {
    (void)arg;
    uint32_t t0 = pex_ms();
    for (int i = 0; i < 8; i++) {
        if (!step_once()) { break; }
        if ((uint32_t)(pex_ms() - t0) >= 20u) { break; }
    }
    if (s_app.auto_stop && s_app.op == OP_IDLE && !s_app.fs_pending) {
        pex_log(PEX_LOG_INFO, "esp_flasher: boot checks complete (%s), auto-stopping",
                mgr_state_str(s_app.mgr_state));
        s_app.task_id = 0;
        stop_all();
#ifndef PEX_HOST_SIDE
        pex_app_exit(0);
#endif
        return PEX_TASK_DONE;
    }
    return PEX_TASK_AGAIN;
}

/* ---- Bus Ops -------------------------------------------------------------- */
static int reply_err(char *reply, size_t cap, int rc, const char *msg) {
    if (reply && cap > 0u) {
        pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    }
    return rc < 0 ? rc : PEX_EINVAL;
}

static int op_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "state", mgr_state_str(s_app.mgr_state));
    pex_jw_str(&w, "phase", s_app.phase_name[0] ? s_app.phase_name : "idle");
    pex_jw_int(&w, "pct", (int64_t)s_app.pct);
    pex_jw_int(&w, "bytes", (int64_t)s_app.img_done);
    pex_jw_int(&w, "total", (int64_t)s_app.img_size);
    pex_jw_str(&w, "active_md5", s_app.active_md5);
    pex_jw_str(&w, "prev_md5", s_app.prev_md5);
    pex_jw_str(&w, "pending_md5", s_app.pending_md5);
    pex_jw_int(&w, "offset", (int64_t)s_app.persisted_offset);
    pex_jw_int(&w, "baud", (int64_t)s_app.persisted_baud);
    pex_jw_int(&w, "active_baud", (int64_t)s_app.job_active_baud);
    pex_jw_int(&w, "block_size", (int64_t)(s_app.job_block_size ? s_app.job_block_size : s_app.def_block_size));
    pex_jw_int(&w, "attempts", (int64_t)s_app.attempts);
    pex_jw_bool(&w, "busy", is_busy_op());
    pex_jw_bool(&w, "managed", s_app.job_managed != 0u);
    pex_jw_bool(&w, "verified", s_app.health_verified != 0u);
    pex_jw_str(&w, "error", s_app.last_error);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_flash(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (is_busy_op()) {
        return reply_err(reply, cap, PEX_EBUSY, "flash operation already in progress");
    }

    char path[ESP_FL_MAX_PATH] = "";
    if (!pex_json_str(params, "path", path, sizeof(path)) || !path[0]) {
        return reply_err(reply, cap, PEX_EINVAL, "missing path");
    }

    pio_uart_cfg_t ucfg = {
        .tx_pin    = s_app.def_tx,
        .rx_pin    = s_app.def_rx,
        .reset_pin = s_app.def_rst,
        .boot_pin  = s_app.def_boot,
        .baud      = 115200u,
    };
    uint32_t offset = 0u;
    uint32_t baud = s_app.def_baud;
    uint32_t blk_sz = s_app.def_block_size;
    uint32_t uncomp_sz = 0u;
    int managed = 0;

    int64_t iv = 0;
    if (pex_json_int(params, "offset", &iv) && iv >= 0) { offset = (uint32_t)iv; }
    if (pex_json_int(params, "baud", &iv) && iv >= 9600 && iv <= 3000000) { baud = (uint32_t)iv; }
    if (pex_json_int(params, "tx", &iv) && iv >= 0 && iv < 48) { ucfg.tx_pin = (uint8_t)iv; }
    if (pex_json_int(params, "rx", &iv) && iv >= 0 && iv < 48) { ucfg.rx_pin = (uint8_t)iv; }
    if (pex_json_int(params, "rst", &iv) && iv >= -1 && iv < 48) { ucfg.reset_pin = (int8_t)iv; }
    if (pex_json_int(params, "boot", &iv) && iv >= -1 && iv < 48) { ucfg.boot_pin = (int8_t)iv; }
    if (pex_json_int(params, "block_size", &iv) && (iv == 1024 || iv == 4096)) { blk_sz = (uint32_t)iv; }
    if (pex_json_int(params, "uncompressed_size", &iv) && iv > 0) { uncomp_sz = (uint32_t)iv; }
    (void)pex_json_bool(params, "managed", &managed);
    {
        int hc = 0;
        if (pex_json_bool(params, "hold_confirm", &hc)) {
            s_app.hold_confirm = (uint8_t)(hc != 0);
        }
    }

    if (ucfg.tx_pin == ucfg.rx_pin) {
        return reply_err(reply, cap, PEX_EINVAL, "tx and rx pins must differ");
    }

    if (managed) {
        start_managed_update(path, offset, baud, &ucfg, blk_sz);
    } else {
        int uses_def_pins = (ucfg.tx_pin == s_app.def_tx && ucfg.rx_pin == s_app.def_rx);
        s_app.last_error[0] = '\0';
        begin_flash_engine(path, offset, baud, &ucfg, blk_sz, 0, 0, uses_def_pins);
    }

    s_app.job_uncomp_size = uncomp_sz;
    s_app.job_has_expect_md5 = 0u;
    char md5_hex[40] = "";
    if (pex_json_str(params, "expect_md5", md5_hex, sizeof(md5_hex)) && strlen(md5_hex) == 32u) {
        if (esp_md5_parse_hex(md5_hex, s_app.job_expect_md5) == 0) {
            s_app.job_has_expect_md5 = 1u;
        }
    }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "started", 1);
    pex_jw_str(&w, "path", path);
    pex_jw_int(&w, "offset", (int64_t)offset);
    pex_jw_int(&w, "baud", (int64_t)baud);
    pex_jw_bool(&w, "managed", managed);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_check(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (is_busy_op() || s_app.op == OP_HEALTH_POLL) {
        return reply_err(reply, cap, PEX_EBUSY, "flasher busy");
    }
    if (params && params[0]) {
        int hc = 0;
        if (pex_json_bool(params, "hold_confirm", &hc)) {
            s_app.hold_confirm = (uint8_t)(hc != 0);
        }
    }
    char upd[ESP_FL_MAX_PATH];
    build_path(upd, sizeof(upd), "update.bin");
    s_app.op = OP_CHECK_UPDATE_BIN;
    fs_kick(pex_fs_stat(upd, &s_app.stat_entry, fs_cb, NULL));

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "checking", 1);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_confirm(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    if (s_app.mgr_state != MGR_TESTING || s_app.op != OP_HEALTH_POLL) {
        return reply_err(reply, cap, PEX_ESTATE, "not in testing state");
    }
    start_promote();

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "confirming", 1);
    pex_jw_str(&w, "pending_md5", s_app.pending_md5);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_rollback(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    if (is_busy_op()) {
        return reply_err(reply, cap, PEX_EBUSY, "flash operation already in progress");
    }
    start_rollback("manual_rollback");

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "rolling_back", 1);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

/* ---- PEX Lifecycle -------------------------------------------------------- */
static void stop_all(void) {
    if (s_app.task_id > 0) {
        (void)pex_sched_cancel(s_app.task_id);
        s_app.task_id = 0;
    }
    close_fd(&s_app.img_fd);
    close_fd(&s_app.copy_src_fd);
    close_fd(&s_app.copy_dst_fd);
    close_fd(&s_app.state_fd);
    uart_close_safe();
    c6_quiesce_set(0);
    s_app.op = OP_IDLE;
    s_app.fs_pending = 0;
    s_app.fs_done = 0;

    if (s_app.ops_registered) {
        (void)pex_bus_op_remove("esp_flasher.status");
        (void)pex_bus_op_remove("esp_flasher.flash");
        (void)pex_bus_op_remove("esp_flasher.check");
        (void)pex_bus_op_remove("esp_flasher.confirm");
        (void)pex_bus_op_remove("esp_flasher.rollback");
        s_app.ops_registered = 0;
    }
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host;

    switch (reason) {
    case PEX_INIT: {
        const pio_uart_ops_t *saved_ops = s_app.uart_override;
        void                 *saved_ctx = s_app.uart_ctx;
        memset(&s_app, 0, sizeof(s_app));
        s_app.uart_override      = saved_ops;
        s_app.uart_ctx           = saved_ctx;
        str_copy(s_app.root_dir, sizeof(s_app.root_dir), ESP_FL_DEFAULT_ROOT);
        s_app.def_tx             = PIO_UART_DEFAULT_TX_PIN;
        s_app.def_rx             = PIO_UART_DEFAULT_RX_PIN;
        s_app.def_rst            = PIO_UART_DEFAULT_RESET_PIN;
        s_app.def_boot           = PIO_UART_DEFAULT_BOOT_PIN;
        s_app.def_baud           = ESP_FL_DEFAULT_BAUD;
        s_app.persisted_baud     = ESP_FL_DEFAULT_BAUD;
        s_app.def_block_size     = ESP_FLASH_BLOCK_DEFAULT;
        s_app.health_timeout_ms  = ESP_FL_DEFAULT_HEALTH_MS;
        s_app.boot_delay_ms      = ESP_FL_DEFAULT_BOOT_DELAY_MS;
        s_app.auto_check         = 1u;
        s_app.auto_stop          = 1u;
        s_app.img_fd             = -1;
        s_app.copy_src_fd        = -1;
        s_app.copy_dst_fd        = -1;
        s_app.state_fd           = -1;
        str_copy(s_app.phase_name, sizeof(s_app.phase_name), "idle");
        return PEX_OK;
    }

    case PEX_APP_RUN: {
        const char *cfg_json = (const char *)arg;
        if (cfg_json && cfg_json[0]) {
            (void)pex_json_str(cfg_json, "root", s_app.root_dir, sizeof(s_app.root_dir));
            int64_t iv = 0;
            if (pex_json_int(cfg_json, "tx", &iv) && iv >= 0 && iv < 48) { s_app.def_tx = (uint8_t)iv; }
            if (pex_json_int(cfg_json, "rx", &iv) && iv >= 0 && iv < 48) { s_app.def_rx = (uint8_t)iv; }
            if (pex_json_int(cfg_json, "rst", &iv) && iv >= -1 && iv < 48) { s_app.def_rst = (int8_t)iv; }
            if (pex_json_int(cfg_json, "boot", &iv) && iv >= -1 && iv < 48) { s_app.def_boot = (int8_t)iv; }
            if (pex_json_int(cfg_json, "baud", &iv) && iv >= 9600 && iv <= 3000000) {
                s_app.def_baud = (uint32_t)iv;
                s_app.persisted_baud = (uint32_t)iv;
            }
            if (pex_json_int(cfg_json, "block_size", &iv) && (iv == 1024 || iv == 4096)) {
                s_app.def_block_size = (uint32_t)iv;
            }
            if (pex_json_int(cfg_json, "health_timeout_ms", &iv) && iv >= 100 && iv <= 120000) {
                s_app.health_timeout_ms = (uint32_t)iv;
            }
            if (pex_json_int(cfg_json, "boot_delay_ms", &iv) && iv >= 0 && iv <= 60000) {
                s_app.boot_delay_ms = (uint32_t)iv;
            }
            int bv = 1;
            if (pex_json_bool(cfg_json, "auto_check", &bv)) {
                s_app.auto_check = (uint8_t)(bv != 0);
            }
            if (pex_json_bool(cfg_json, "auto_stop", &bv)) {
                s_app.auto_stop = (uint8_t)(bv != 0);
            }
            if (pex_json_bool(cfg_json, "hold_confirm", &bv)) {
                s_app.hold_confirm = (uint8_t)(bv != 0);
            }
        }
        s_app.boot_scan_done = 0u;
        s_app.lfs_boot_checked = 0u;
        s_app.sd_wait_tries = 0u;

        if (!s_app.ops_registered) {
            int rc = pex_bus_op("esp_flasher.status", op_status, NULL);
            if (rc < 0) { return rc; }
            rc = pex_bus_op("esp_flasher.flash", op_flash, NULL);
            if (rc < 0) { stop_all(); return rc; }
            rc = pex_bus_op("esp_flasher.check", op_check, NULL);
            if (rc < 0) { stop_all(); return rc; }
            rc = pex_bus_op("esp_flasher.confirm", op_confirm, NULL);
            if (rc < 0) { stop_all(); return rc; }
            rc = pex_bus_op("esp_flasher.rollback", op_rollback, NULL);
            if (rc < 0) { stop_all(); return rc; }
            if (pex_avail(pex_bus_declare_events)) {
                static const pex_ev_desc_t k_evs[] = {
                    { "esp_flasher.progress", PEX_EV_HIGH,  0u },
                    { "esp_flasher.event",    PEX_EV_STATE, 0u },
                };
                (void)pex_bus_declare_events(k_evs, 2u);
            }
            s_app.ops_registered = 1;
        }

        if (s_app.task_id <= 0) {
            int tid = pex_sched_every(ESP_FL_TICK_MS, tick_cb, NULL);
            if (tid <= 0) {
                stop_all();
                return tid < 0 ? tid : PEX_ENOMEM;
            }
            s_app.task_id = tid;
        }

        s_app.wait_until = pex_ms() + s_app.boot_delay_ms;
        s_app.op = OP_BOOT_WAIT;
        return PEX_OK;
    }

    case PEX_APP_STOP:
    case PEX_DEINIT:
        stop_all();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}
