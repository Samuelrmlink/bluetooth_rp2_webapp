/*
 * RP2350 / RP2040 platform adapter for BTGW-OTA v1 (.ota.tar) and Self-TBYB.
 *
 * Bridges src/ota/ota_pkg.{h,c} and src/ota/ota_tbyb.{h,c} to LittleFS,
 * optional SD card (Mode A), img_mgmt A/B flash streaming, cooperative PEX
 * install, network/BLE/ICMP TBYB gates, and Pipe Protocol ota.* events.
 *
 * Transiently allocates ota_pkg_t / ota_tbyb_t in PSRAM (when CONFIG_PSRAM)
 * or heap/PEX pool only while active so idle SRAM cost is near zero.
 */
#ifndef BTGW_OTA_PKG_PICO_H
#define BTGW_OTA_PKG_PICO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ota/ota_pkg.h"

/* Host firmware stream callbacks supplied by img_mgmt.c */
typedef struct {
    int  (*fw_begin)(void *ctx, uint32_t payload_size, ota_step_enc_t enc,
                     const uint8_t *base_sha256, const uint8_t *target_sha256,
                     uint32_t target_size);
    int  (*fw_write)(void *ctx, const uint8_t *data, size_t len);
    int  (*fw_finish)(void *ctx, uint8_t out_hash[32]);
    void (*fw_abort)(void *ctx);
    int  (*running_fw_sha256)(void *ctx, uint8_t out_sha256[32]);
    void *ctx;
} ota_pkg_fw_hooks_t;

typedef struct {
    int      err_code;
    char     pkg_id[OTA_PKG_ID_MAX + 1];
    char     err_msg[80];
    char     fail_step_id[32];
    char     fail_dst[OTA_PKG_PATH_MAX];
    uint32_t verified_count;
    bool     has_fw_flash;
    bool     arm;
    bool     reboot;
    bool     needs_tbyb;
    ota_pkg_mode_t mode;
} ota_pkg_last_info_t;

/* Early-boot crash/watchdog/power-loss config rollback recovery.
 * Call immediately after fs_init() and BEFORE cfg_load() / wifi_init() / wg_init(). */
void ota_pkg_pico_boot_recover(void);

/* Initialize post-boot TBYB / post-confirm runner (call from ota_init()). */
void ota_pkg_pico_init(void);

/* Cooperative main-loop step (call from ota_tick()). */
void ota_pkg_pico_poll(uint32_t now_ms);

/* Stream ingestion hooks invoked by img_mgmt.c when a ustar .ota.tar is detected. */
int  ota_pkg_pico_stream_begin(const ota_pkg_fw_hooks_t *fw, bool allow_unsigned,
                               bool arm_def, bool reboot_def);
int  ota_pkg_pico_stream_feed(const uint8_t *data, size_t len);
int  ota_pkg_pico_stream_finish(ota_pkg_result_t *out_res);
void ota_pkg_pico_stream_abort(void);

/* Mode A: start cooperative SD/LFS .ota.tar ingestion from path ("sd:/..." or "lfs:/..."). */
int  ota_pkg_pico_apply_path(const char *path, bool arm, bool reboot, bool allow_unsigned,
                             char *err_buf, size_t err_cap);

/* Manual TBYB confirmation ("pipe", "mcumgr_ble", "mcumgr_udp") and abort/revert. */
bool ota_pkg_pico_tbyb_active(void);
bool ota_pkg_pico_busy(void);
int  ota_pkg_pico_confirm(const char *channel);
int  ota_pkg_pico_abort(const char *reason);

/* Render JSON status snippet for ota.status. */
size_t ota_pkg_pico_status_json(char *dst, size_t cap);

/* Snapshot last ingestion result / failure details (for HTTP POST /api/ota responses). */
void ota_pkg_pico_last_info(ota_pkg_last_info_t *out);

#endif /* BTGW_OTA_PKG_PICO_H */
