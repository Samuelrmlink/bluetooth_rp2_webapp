/*
 * BTGW-OTA v1 persistent checkpoint, crash-safe config rollback, and
 * cooperative non-blocking Self-TBYB + post-confirm execution engine.
 *
 * Implements docs/OTA_PACKAGE_SPEC.md Sections 5, 6, and 8:
 *   - Zero-heap ota/state.json serializer/deserializer.
 *   - ota_tbyb_boot_recover(): called early in boot BEFORE wifi_init()/wg_init()
 *     to restore backed-up configs after a hard crash, watchdog reset, or power
 *     loss during trial boot.
 *   - ota_tbyb_poll(): cooperative state machine running TBYB gates (auto,
 *     manual, hybrid), ota_buy(), and post-confirm steps (BTGD file_delta,
 *     file_put, file_delete, pex_install, pex_uninstall, coproc_flash) at
 *     <= 1 flash sector (4 KB) per tick.
 */
#ifndef BTGW_OTA_TBYB_H
#define BTGW_OTA_TBYB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ota/delta.h"
#include "ota/ota_pkg.h"

typedef enum {
    OTA_TBYB_OK                = 0,
    OTA_TBYB_ERR_ARG           = -1,
    OTA_TBYB_ERR_STATE         = -2,
    OTA_TBYB_ERR_MANIFEST      = -3,
    OTA_TBYB_ERR_CHANNEL       = -4,
    OTA_TBYB_ERR_GATES_PENDING = -5,
    OTA_TBYB_ERR_IO            = -6,
    OTA_TBYB_ERR_NOT_ACTIVE    = -7,
} ota_tbyb_err_t;

typedef enum {
    OTA_COPROC_IDLE = 0,
    OTA_COPROC_RUNNING,
    OTA_COPROC_VERIFIED,
    OTA_COPROC_ROLLED_BACK,
    OTA_COPROC_FAILED,
} ota_coproc_status_t;

/* Persistent checkpoint stored in lfs:/ota/state.json */
typedef struct {
    char           schema[24];
    char           pkg_id[OTA_PKG_ID_MAX + 1];
    char           version[OTA_PKG_VER_MAX + 1];
    ota_pkg_mode_t mode;
    char           tar_path[OTA_PKG_PATH_MAX];
    uint8_t        manifest_sha256[32];
    bool           has_manifest_sha256;
    ota_phase_t    phase;
    uint8_t        next_step;
    int8_t         armed_slot;
    int8_t         prev_slot;
    bool           has_fw_flash;
    bool           coproc_flashed;
    bool           coproc_rollback_needed;
    uint8_t        coproc_target; /* ota_coproc_target_t */
    char           cfg_backed_up[OTA_PKG_MAX_CFGS][OTA_PKG_PATH_MAX];
    uint8_t        cfg_backed_up_count;
    char           cfg_created[OTA_PKG_MAX_CFGS][OTA_PKG_PATH_MAX];
    uint8_t        cfg_created_count;
    uint32_t       step_offsets[OTA_PKG_MAX_STEPS];
    uint8_t        step_offset_count;
    uint32_t       tbyb_deadline_ms;
    char           error[80];
} ota_tbyb_state_t;

/* Platform vtable for ota_tbyb */
typedef struct {
    void *ctx;

    /* LittleFS operations */
    void *(*fs_open_read)(void *ctx, const char *path, size_t *out_size);
    int   (*fs_read)(void *ctx, void *handle, uint8_t *buf, size_t len);
    int   (*fs_read_at)(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len); /* optional */
    void *(*fs_open_write)(void *ctx, const char *path);
    int   (*fs_write)(void *ctx, void *handle, const uint8_t *data, size_t len);
    int   (*fs_close)(void *ctx, void *handle, bool abort_write);
    int   (*fs_replace)(void *ctx, const char *src, const char *dst);
    int   (*fs_remove)(void *ctx, const char *path);
    int   (*fs_mkdir)(void *ctx, const char *path);
    int   (*fs_stat)(void *ctx, const char *path, size_t *out_size);
    int   (*fs_remove_tree)(void *ctx, const char *dir_prefix); /* optional */

    /* SD card random-access read (Mode A) */
    int   (*sd_read_at)(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len);

    /* Firmware slot / TBYB boot ROM hooks */
    bool  (*buy_pending)(void *ctx);
    int   (*buy)(void *ctx);
    int   (*slot_active)(void *ctx); /* optional: 0/1 or -1 */
    void  (*reboot)(void *ctx, bool flash_update_other);

    /* Composable TBYB gate probe callbacks (non-blocking) */
    ota_gate_state_t (*probe_uplink)(void *ctx, const char *iface);
    ota_gate_state_t (*probe_icmp_ping)(void *ctx, const char *host, uint16_t count,
                                        uint16_t interval_ms, uint32_t now_ms, uint16_t *out_ok);
    ota_gate_state_t (*probe_tcp_connect)(void *ctx, const char *host, uint16_t port, uint32_t now_ms);
    ota_gate_state_t (*probe_http)(void *ctx, const char *url, uint16_t expect_status, uint32_t now_ms);
    ota_gate_state_t (*probe_ble_ready)(void *ctx);
    ota_gate_state_t (*probe_c6_ready)(void *ctx);
    ota_gate_state_t (*probe_pipe_client)(void *ctx, const char *transport);

    /* Cooperative post-confirm handlers (<= 1 flash sector per call) */
    int   (*pex_install_step)(void *ctx, const char *name, const char *src_path,
                              bool is_sd, uint32_t tar_off, uint32_t size,
                              bool start_after, bool autostart,
                              bool *done_out, uint32_t *bytes_done_out);
    int   (*pex_uninstall)(void *ctx, const char *name);
    int   (*coproc_promote)(void *ctx, ota_coproc_target_t target,
                            const char *src_path, bool is_sd,
                            uint32_t tar_off, uint32_t size, ota_step_enc_t enc,
                            bool *done_out, uint32_t *bytes_done_out); /* optional */
    void  (*launch_coproc_flasher)(void *ctx);  /* optional fallback */
    void  (*discard_pending_coproc)(void *ctx); /* optional */

    /* Cooperative pre-confirm RF co-processor flash / confirm / rollback hooks */
    int   (*coproc_flash_start)(void *ctx, ota_coproc_target_t target,
                                bool hold_confirm); /* optional */
    ota_coproc_status_t (*coproc_poll)(void *ctx, ota_coproc_target_t target,
                                       uint8_t *pct_out, char *err_out,
                                       size_t err_cap); /* optional */
    int   (*coproc_confirm)(void *ctx, ota_coproc_target_t target);        /* optional */
    int   (*coproc_rollback_start)(void *ctx, ota_coproc_target_t target); /* optional */

    /* Pipe Protocol event emitter (optional) */
    void  (*emit_event)(void *ctx, const char *ev_name, const char *json_payload);
} ota_tbyb_io_t;

typedef struct {
    ota_tbyb_io_t      io;
    ota_tbyb_state_t   state;
    ota_pkg_manifest_t manifest;
    bool               active;
    bool               manifest_loaded;

    /* TBYB timing & gate tracking */
    uint32_t           start_ms;
    uint32_t           timeout_ms;
    ota_gate_state_t   gate_states[OTA_PKG_MAX_GATES];
    uint16_t           gate_ok_counts[OTA_PKG_MAX_GATES];
    bool               gates_all_passed;
    bool               manual_confirmed;
    bool               abort_requested;
    char               abort_reason[48];
    uint8_t            steps_done;

    /* Cooperative pre-confirm / rollback RF co-processor tracking */
    int8_t             coproc_step_idx;
    bool               coproc_flash_started;
    bool               coproc_rb_started;
    bool               coproc_rb_reboot_after;
    uint8_t            coproc_last_pct;
    uint32_t           coproc_start_ms;

    /* Cooperative post-confirm step sub-state */
    uint8_t            step_substate;
    void              *src_handle;
    void              *dst_handle;
    char               dst_tmp_path[OTA_PKG_PATH_MAX + 8];
    char               delta_base_path[OTA_PKG_PATH_MAX];
    uint32_t           delta_reconstructed_size;
    uint32_t           step_off;
    uint32_t           tick_write_bytes;
    sha256_ctx_t       step_sha;
    delta_dec_t        delta;
    bool               delta_hdr_ok;
    uint8_t            delta_in_buf[64];
    uint8_t            delta_in_pos;
    uint8_t            delta_in_len;
    bool               last_completed_written;
    uint8_t            manifest_scratch[OTA_PKG_MANIFEST_MAX + 1];
} ota_tbyb_t;

/* Serialize / deserialize ota/state.json (zero heap).
 * Serialize returns bytes written (>= 0) or negative on buffer overflow. */
int  ota_tbyb_state_serialize(const ota_tbyb_state_t *st, char *dst, size_t cap);
int  ota_tbyb_state_deserialize(const char *json, size_t len, ota_tbyb_state_t *out);
int  ota_tbyb_state_load(const ota_tbyb_io_t *io, ota_tbyb_state_t *out);
int  ota_tbyb_state_save(const ota_tbyb_io_t *io, const ota_tbyb_state_t *st);

/* Early-boot crash/watchdog/power-loss recovery.
 * MUST be called BEFORE wifi_init() / wg_init().
 * Returns 1 if rollback recovery was performed, 0 if no recovery needed, < 0 on I/O error. */
int  ota_tbyb_boot_recover(const ota_tbyb_io_t *io);

/* Initialize cooperative TBYB + post-confirm engine from ota/state.json.
 * Returns OTA_TBYB_OK (even when idle) or negative error. */
int  ota_tbyb_init(ota_tbyb_t *t, const ota_tbyb_io_t *io, uint32_t now_ms);

/* Run at most ONE cooperative work unit (<= 1 flash sector / 4 KB). */
void ota_tbyb_poll(ota_tbyb_t *t, uint32_t now_ms);

/* Explicit manual confirmation on a named channel ("pipe", "mcumgr_ble", "mcumgr_udp"). */
int  ota_tbyb_confirm(ota_tbyb_t *t, const char *channel);

/* Explicit operator abort / revert during TBYB trial. */
int  ota_tbyb_abort(ota_tbyb_t *t, const char *reason, uint32_t now_ms);

/* True while TBYB probing or post-confirm execution is active. */
bool ota_tbyb_active(const ota_tbyb_t *t);

/* Render ota.state JSON snapshot into dst. */
size_t ota_tbyb_status_json(const ota_tbyb_t *t, uint32_t now_ms, char *dst, size_t cap);

#endif /* BTGW_OTA_TBYB_H */
