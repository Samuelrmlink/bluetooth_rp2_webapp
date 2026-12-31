/*
 * Unified streaming OTA ingestion & multi-stage sequencer interface.
 *
 * Shared by:
 *   - MCUmgr SMP image upload (src/ota/img_mgmt.c)
 *   - Direct HTTP streaming OTA (POST /api/ota in src/net/http.c)
 *   - Non-blocking SD card / LittleFS OTA sequencer (src/ota/ota_seq.c)
 */
#ifndef OTA_STREAM_H
#define OTA_STREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Begin a streaming OTA upload (full signed image, BTGD delta, MCUboot-wrapped,
 * BTGB multi-image bundle, or BTGW-OTA v1 .ota.tar). Returns 0 or error. */
int  img_mgmt_stream_begin(uint32_t total_len, const uint8_t *opt_sha32);
void img_mgmt_stream_set_allow_unsigned(bool allow);

/* Feed an arbitrary chunk of bytes into the active OTA stream. */
int  img_mgmt_stream_feed(const uint8_t *data, size_t len);

/* Verify & atomically commit once all total_len bytes have been fed. */
int  img_mgmt_stream_finish(uint8_t out_hash[32], bool *out_has_host_fw, uint8_t *out_staged_files);

/* Abort an active upload, closing/deleting any temporary staging files. */
void img_mgmt_stream_abort(void);

/* Arm the inactive slot for try-before-you-buy test boot on next reset. */
int  img_mgmt_arm_inactive(void);

/* Disarm any pending inactive-slot test boot. */
void img_mgmt_disarm(void);

/* Confirm the running TBYB image (ota_buy) and advance any pending post-confirm
 * sequence steps (e.g. promoting staged ESP32-C6 co-processor firmware). */
int  img_mgmt_confirm_running(void);

/* Schedule a deferred reboot (so HTTP/WS/SMP replies flush cleanly first). */
void smp_os_schedule_reboot(uint32_t delay_ms);

/* Post-confirm hook implemented by ota_seq.c (weak if ota_seq not linked). */
void ota_seq_on_confirmed(void);

#endif
