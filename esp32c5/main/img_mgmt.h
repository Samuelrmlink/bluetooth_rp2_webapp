#ifndef C5_IMG_MGMT_H
#define C5_IMG_MGMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void img_mgmt_status_json(char *dst, size_t cap);

/* Streaming OTA upload API (shares flash writing, delta decoding, .ota.tar
 * package ingestion, and ECDSA P-256 signature verification with MCUmgr SMP).
 * Returns 0 on success, or an SMP MGMT_ERR_* / SMP_GERR(IMG_ERR_*) code. */
int  img_mgmt_stream_begin(uint32_t total_len, const uint8_t *opt_sha32);
int  img_mgmt_stream_feed(const uint8_t *data, size_t len);
int  img_mgmt_stream_finish(uint8_t out_hash[32]);
void img_mgmt_stream_abort(void);
void img_mgmt_stream_set_allow_unsigned(bool allow);

/* Arm the inactive OTA slot for test boot on the next reset. */
int  img_mgmt_arm_inactive(void);

/* Confirm running image (cancel rollback) or mark invalid and reboot to previous slot. */
int  img_mgmt_confirm(void);
void img_mgmt_rollback_and_reboot(void);
bool img_mgmt_pending_verify(void);
int  img_mgmt_running_slot(void);
bool img_mgmt_get_running_base(uint32_t *len_out, uint8_t sha_out[32]);

/* ECDSA P-256 signature verification against OTA_PUBKEY (via PSA Crypto). */
bool img_mgmt_verify_sig(const uint8_t digest[32], const uint8_t sig[64]);

/* Map an img_mgmt error code to a short message and HTTP status (400/409/500). */
const char *img_mgmt_err_str(int rc, int *http_status);

#endif
