/*
 * BTGW-OTA v1 (.ota.tar) zero-heap streaming package ingestion engine.
 *
 * Implements docs/OTA_PACKAGE_SPEC.md:
 *   - Built on src/fs/fs_untar.h (zero heap, arbitrary chunk sizes).
 *   - Platform-independent vtable (ota_pkg_io_t) for LittleFS, SD, A/B flash
 *     slot streaming, ECDSA P-256 verification (defaulting to uECC_verify +
 *     OTA_PUBKEY when uECC.h is available), and Pipe Protocol events.
 *   - Enforces manifest.json first (<= 8192 B), manifest.sig second (64 B raw
 *     ECDSA P-256 r||s over SHA-256(manifest.json)) BEFORE any flash erase or
 *     LittleFS write.
 *   - Supports Mode B (zero-staging streaming) and Mode A (SD-staged in-place
 *     indexing with zero duplicate extraction to LittleFS).
 */
#ifndef BTGW_OTA_PKG_H
#define BTGW_OTA_PKG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "crypto/sha256.h"
#include "fs/fs_untar.h"

#define OTA_PKG_MANIFEST_MAX  8192u
#define OTA_PKG_SIG_LEN       64u
#define OTA_PKG_MAX_STEPS     24u
#define OTA_PKG_MAX_GATES     8u
#define OTA_PKG_MAX_CFGS      8u
#define OTA_PKG_MAX_CHANNELS  4u
#define OTA_PKG_ID_MAX        48u
#define OTA_PKG_VER_MAX       32u
#define OTA_PKG_PATH_MAX      72u
#define OTA_PKG_SECTOR_SIZE   4096u

typedef enum {
    OTA_PKG_OK               = 0,
    OTA_PKG_ERR_ARG          = -1,
    OTA_PKG_ERR_TAR          = -2,
    OTA_PKG_ERR_MANIFEST     = -3,
    OTA_PKG_ERR_SIG          = -4,
    OTA_PKG_ERR_BOARD        = -5,
    OTA_PKG_ERR_ARCH         = -6,
    OTA_PKG_ERR_BASE_FW      = -7,
    OTA_PKG_ERR_CHAIN        = -8,
    OTA_PKG_ERR_STAGING      = -9,
    OTA_PKG_ERR_NOSPC        = -10,
    OTA_PKG_ERR_UNEXPECTED   = -11,
    OTA_PKG_ERR_SIZE         = -12,
    OTA_PKG_ERR_HASH         = -13,
    OTA_PKG_ERR_ORDER        = -14,
    OTA_PKG_ERR_IO           = -15,
    OTA_PKG_ERR_FW           = -16,
    OTA_PKG_ERR_INCOMPLETE   = -17,
    OTA_PKG_ERR_BASE_FILE    = -18,
} ota_pkg_err_t;

typedef enum {
    OTA_PKG_MODE_STREAM = 0, /* Mode B: zero-staging streaming */
    OTA_PKG_MODE_SD     = 1, /* Mode A: SD-staged in-place indexing */
} ota_pkg_mode_t;

/* Canonical phase enum (docs/OTA_PACKAGE_SPEC.md Section 8.2). */
typedef enum {
    OTA_PHASE_IDLE = 0,
    OTA_PHASE_RECEIVING,
    OTA_PHASE_VERIFYING,
    OTA_PHASE_STAGING_CFG,
    OTA_PHASE_STAGING_FILES,
    OTA_PHASE_FLASHING_FW,
    OTA_PHASE_ARMING,
    OTA_PHASE_ARMED,
    OTA_PHASE_REBOOTING,
    OTA_PHASE_TRIAL_BOOT,
    OTA_PHASE_APPLYING_CFG,
    OTA_PHASE_PROBING_TBYB,
    OTA_PHASE_AWAITING_CONFIRM,
    OTA_PHASE_CONFIRMING,
    OTA_PHASE_APPLYING_DELTAS,
    OTA_PHASE_INSTALLING_PEX,
    OTA_PHASE_FLASHING_COPROC,
    OTA_PHASE_COMPLETE,
    OTA_PHASE_REVERTING,
    OTA_PHASE_ROLLING_BACK_COPROC,
    OTA_PHASE_REVERTED,
    OTA_PHASE_ERROR,
} ota_phase_t;

typedef enum {
    OTA_OP_NONE = 0,
    OTA_OP_CFG_PUT,
    OTA_OP_FILE_PUT,
    OTA_OP_FILE_DELTA,
    OTA_OP_FILE_DELETE,
    OTA_OP_PEX_INSTALL,
    OTA_OP_PEX_UNINSTALL,
    OTA_OP_COPROC_FLASH,
    OTA_OP_FW_FLASH,
} ota_step_op_t;

typedef enum {
    OTA_STEP_PHASE_PRE_REBOOT   = 0,
    OTA_STEP_PHASE_FLASH_SLOT   = 1,
    OTA_STEP_PHASE_PRE_CONFIRM  = 2,
    OTA_STEP_PHASE_POST_CONFIRM = 3,
} ota_step_phase_t;

typedef enum {
    OTA_COPROC_ESP32C6  = 0, /* Fruit Jam ESP32-C6 co-processor (default) */
    OTA_COPROC_CYW43439 = 1, /* Pico 2 W / Pico W / Waveshare CYW43439 partition */
} ota_coproc_target_t;

typedef enum {
    OTA_ENC_RAW  = 0,
    OTA_ENC_BTGD = 1,
    OTA_ENC_ZLIB = 2,
} ota_step_enc_t;

typedef enum {
    OTA_TBYB_AUTO   = 0,
    OTA_TBYB_MANUAL = 1,
    OTA_TBYB_HYBRID = 2,
} ota_tbyb_mode_t;

typedef enum {
    OTA_GATE_NONE = 0,
    OTA_GATE_UPLINK,
    OTA_GATE_ICMP_PING,
    OTA_GATE_TCP_CONNECT,
    OTA_GATE_HTTP_PROBE,
    OTA_GATE_BLE_READY,
    OTA_GATE_C6_READY,
    OTA_GATE_PIPE_CLIENT,
} ota_gate_type_t;

typedef enum {
    OTA_GATE_PENDING = 0,
    OTA_GATE_PROBING,
    OTA_GATE_PASS,
    OTA_GATE_FAIL,
} ota_gate_state_t;

typedef struct {
    ota_gate_type_t type;
    char     interface_name[16]; /* uplink: wifi|wireguard|eth|usb_ncm|any */
    char     host[64];           /* icmp_ping / tcp_connect / http_probe url */
    char     transport[16];      /* pipe_client: any|ws|ble_nus|serial */
    uint16_t port;               /* tcp_connect */
    uint16_t expect_status;      /* http_probe (default 200) */
    uint16_t count;              /* icmp_ping (default 2) */
    uint16_t interval_ms;        /* icmp_ping (default 2000) */
    uint16_t timeout_s;          /* per-gate timeout (0 = tbyb.timeout_s) */
} ota_tbyb_gate_t;

typedef struct {
    bool            present;
    ota_tbyb_mode_t mode;
    uint32_t        timeout_s;                /* default 180 */
    uint32_t        min_uptime_s;             /* default 10 */
    bool            revert_configs_on_fail;   /* default true */
    bool            require_gates_for_manual; /* hybrid: default true */
    ota_tbyb_gate_t gates[OTA_PKG_MAX_GATES];
    uint8_t         gate_count;
    char            manual_channels[OTA_PKG_MAX_CHANNELS][20];
    uint8_t         manual_channel_count;
} ota_tbyb_cfg_t;

typedef struct {
    char             id[32];
    ota_step_phase_t phase;
    ota_step_op_t    op;
    ota_step_enc_t   encoding;
    uint8_t          coproc_target; /* ota_coproc_target_t (for OTA_OP_COPROC_FLASH) */
    char             file[OTA_PKG_PATH_MAX];
    char             dst[OTA_PKG_PATH_MAX];
    char             base_path[OTA_PKG_PATH_MAX]; /* optional base path for btgd pex_install */
    char             name[32];
    uint32_t         size;
    uint32_t         uncomp_size;
    uint32_t         target_size;
    uint8_t          sha256[32];
    bool             has_sha256;
    uint8_t          base_sha256[32];
    bool             has_base_sha256;
    uint8_t          target_sha256[32];
    bool             has_target_sha256;
    bool             backup;
    bool             optional;
    bool             start_after;
    bool             autostart;
    bool             arm;
    bool             reboot;
    /* Runtime ingest tracking */
    bool             received;
    uint32_t         tar_data_off;
} ota_pkg_step_t;

typedef struct {
    char     schema[24];
    char     pkg_id[OTA_PKG_ID_MAX + 1];
    char     version[OTA_PKG_VER_MAX + 1];
    char     created_utc[32];

    /* target */
    char     target_board[32];
    char     target_arch[24];
    char     target_pex_arch[16];
    char     target_min_fw_version[OTA_PKG_VER_MAX + 1];
    uint8_t  target_base_fw_sha256[32];
    bool     has_target_base_fw_sha256;

    /* staging */
    char     staging_prefer[16];
    bool     staging_allow_streaming;
    uint32_t staging_min_lfs_free_bytes;
    uint32_t staging_min_sd_free_bytes;

    /* stage_chain */
    uint8_t  chain_index;
    uint8_t  chain_total;
    char     chain_requires_pkg_id[OTA_PKG_ID_MAX + 1];

    /* tbyb */
    ota_tbyb_cfg_t tbyb;

    /* steps */
    ota_pkg_step_t steps[OTA_PKG_MAX_STEPS];
    uint8_t        step_count;

    /* derived flags */
    bool     has_fw_flash;
    bool     has_coproc_flash;
    int8_t   fw_step_idx;
} ota_pkg_manifest_t;

/* Platform I/O vtable for ota_pkg. */
typedef struct {
    void *ctx;

    /* LittleFS operations */
    void    *(*fs_open_read)(void *ctx, const char *path, size_t *out_size);
    int      (*fs_read)(void *ctx, void *handle, uint8_t *buf, size_t len);
    void    *(*fs_open_write)(void *ctx, const char *path);
    int      (*fs_write)(void *ctx, void *handle, const uint8_t *data, size_t len);
    int      (*fs_close)(void *ctx, void *handle, bool abort_write);
    int      (*fs_replace)(void *ctx, const char *src, const char *dst);
    int      (*fs_remove)(void *ctx, const char *path);
    int      (*fs_mkdir)(void *ctx, const char *path);
    int      (*fs_stat)(void *ctx, const char *path, size_t *out_size);
    uint32_t (*fs_free_bytes)(void *ctx);
    int      (*fs_remove_tree)(void *ctx, const char *dir_prefix); /* optional */

    /* SD card operations (Mode A) */
    int      (*sd_read_at)(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len);
    uint32_t (*sd_free_bytes)(void *ctx);

    /* Inactive firmware flash slot streaming */
    int      (*fw_begin)(void *ctx, uint32_t payload_size, ota_step_enc_t enc,
                         const uint8_t *base_sha256, const uint8_t *target_sha256,
                         uint32_t target_size);
    int      (*fw_write)(void *ctx, const uint8_t *data, size_t len);
    int      (*fw_finish)(void *ctx, uint8_t out_hash[32]);
    void     (*fw_abort)(void *ctx);
    int      (*running_fw_sha256)(void *ctx, uint8_t out_sha256[32]);

    /* ECDSA P-256 verification over SHA-256 digest (optional: defaults to uECC_verify + OTA_PUBKEY). */
    bool     (*ecdsa_verify)(void *ctx, const uint8_t hash32[32], const uint8_t sig64[64]);

    /* Pipe Protocol event callback (optional). */
    void     (*on_event)(void *ctx, const char *ev_name, const char *json_payload);
} ota_pkg_io_t;

typedef struct {
    ota_pkg_mode_t mode;
    const char    *tar_path;             /* Mode A: e.g. "sd:/ota/pkg.ota.tar" */
    bool           allow_unsigned;       /* Client passed allow_unsigned=true */
    bool           dev_unsigned_enabled; /* Hard-clamped false when !CONFIG_PEX_ALLOW_UNSIGNED */
    bool           arm_default;          /* Default true */
    bool           reboot_default;       /* Default true */
    const char    *board;                /* Local board id (optional) */
    const char    *arch;                 /* Local arch id (optional) */
    const char    *pex_arch;             /* Local pex_arch id (optional) */
    const char    *fw_version;           /* Running firmware version (optional) */
    int8_t         active_slot;          /* Current slot (0/1, or -1) */
    int8_t         target_slot;          /* Inactive slot (1/0, or -1) */
} ota_pkg_opts_t;

typedef struct {
    char           pkg_id[OTA_PKG_ID_MAX + 1];
    char           version[OTA_PKG_VER_MAX + 1];
    ota_pkg_mode_t mode;
    uint8_t        manifest_sha256[32];
    uint8_t        fw_hash[32];
    uint32_t       verified_count;
    bool           has_fw_flash;
    bool           arm;
    bool           reboot;
    bool           has_post_confirm;
    bool           needs_tbyb;
} ota_pkg_result_t;

typedef struct {
    ota_pkg_io_t       io;
    ota_pkg_opts_t     opts;
    char               tar_path[OTA_PKG_PATH_MAX];
    char               local_board[32];
    char               local_arch[24];
    char               local_pex_arch[16];

    fs_untar_t         untar;
    uint32_t           tar_byte_pos;
    uint32_t           member_index;
    ota_phase_t        phase;
    int                err_code;
    char               err_msg[80];
    uint32_t           verified_count;
    char               fail_step_id[32];
    char               fail_dst[OTA_PKG_PATH_MAX];
    bool               aborted;
    bool               finished;

    /* Manifest + signature buffering */
    uint8_t            manifest_buf[OTA_PKG_MANIFEST_MAX + 1];
    uint32_t           manifest_len;
    uint8_t            manifest_sha256[32];
    bool               manifest_parsed;
    uint8_t            sig_buf[OTA_PKG_SIG_LEN];
    uint32_t           sig_len;
    bool               sig_verified;
    bool               preflight_done;
    ota_pkg_manifest_t manifest;

    /* Current member streaming state */
    uint8_t            cur_kind;      /* 0=none, 1=manifest, 2=sig, 3=step */
    int8_t             cur_step_idx;
    sha256_ctx_t       member_sha;
    uint32_t           member_bytes;
    void              *dst_handle;
    char               dst_tmp_path[OTA_PKG_PATH_MAX + 8];
    char               dst_stage_path[OTA_PKG_PATH_MAX];
    bool               fw_started;
    bool               fw_finished;
    uint8_t            fw_hash[32];

    /* Config rollback tracking */
    char               cfg_backed_up[OTA_PKG_MAX_CFGS][OTA_PKG_PATH_MAX];
    uint8_t            cfg_backed_up_count;
    char               cfg_created[OTA_PKG_MAX_CFGS][OTA_PKG_PATH_MAX];
    uint8_t            cfg_created_count;

    /* Staged files tracked for deterministic cleanup on abort */
    char               staged_files[OTA_PKG_MAX_STEPS][OTA_PKG_PATH_MAX];
    uint8_t            staged_file_count;
    bool               coproc_staged;
    bool               coproc_is_zlib;
    uint8_t            coproc_staged_target; /* ota_coproc_target_t */
} ota_pkg_t;

/* Detect POSIX/GNU ustar archive magic ("ustar" at byte offset 257). */
bool ota_pkg_detect_ustar(const uint8_t *hdr, size_t len);

/* Initialize options struct with safe defaults. */
void ota_pkg_opts_init(ota_pkg_opts_t *opts);

/* Initialize streaming ingestion engine. Returns OTA_PKG_OK or negative error. */
int  ota_pkg_init(ota_pkg_t *p, const ota_pkg_io_t *io, const ota_pkg_opts_t *opts);

/* Feed arbitrary-sized chunk of .ota.tar stream. Returns OTA_PKG_OK or negative error. */
int  ota_pkg_feed(ota_pkg_t *p, const uint8_t *data, size_t len);

/* Finalize ingestion at tar EOF, verify inner FW, commit pre_reboot configs and
 * write ota/state.json atomically. Returns OTA_PKG_OK or negative error. */
int  ota_pkg_finish(ota_pkg_t *p, ota_pkg_result_t *out_res);

/* Abort an in-flight ingestion cleanly: cleans ota/stage/, aborts FW stream,
 * leaves live configs and running slot completely untouched. */
void ota_pkg_abort(ota_pkg_t *p);

/* Standalone zero-heap manifest.json parser (also used by ota_tbyb). */
int  ota_pkg_parse_manifest(const char *json, size_t len, ota_pkg_manifest_t *out,
                            char *err_buf, size_t err_cap);

/* Deterministic Mode B staging path for a given step.
 * BTGD deltas stage under ota/stage/deltas/<idx>.btgd for inline packing and
 * immediate per-step block reclamation. */
bool ota_pkg_step_staged_path(uint8_t step_idx, const ota_pkg_step_t *st,
                              char *dst, size_t cap);

/* Resolve base file path for a BTGD pex_install step (base_path if set, else
 * pex/<name>.<pex_arch>.pex or pex/<name>.pex). */
bool ota_pkg_pex_base_path(const ota_pkg_manifest_t *m, const ota_pkg_step_t *st,
                           const char *local_pex_arch, char *dst, size_t cap);

/* Canonical phase / op / mode string helpers. */
const char  *ota_phase_name(ota_phase_t p);
ota_phase_t  ota_phase_from_name(const char *s);
const char  *ota_step_op_name(ota_step_op_t op);
const char  *ota_coproc_target_name(ota_coproc_target_t t);
ota_coproc_target_t ota_coproc_target_from_name(const char *s);
const char  *ota_tbyb_mode_name(ota_tbyb_mode_t m);
const char  *ota_gate_type_name(ota_gate_type_t g);
const char  *ota_gate_state_name(ota_gate_state_t s);

/* Hex encoding / decoding helpers (shared with ota_tbyb). */
void ota_hex_encode(const uint8_t *src, size_t n, char *dst);
bool ota_hex_decode(const char *hex, uint8_t *dst, size_t n);

#endif /* BTGW_OTA_PKG_H */
