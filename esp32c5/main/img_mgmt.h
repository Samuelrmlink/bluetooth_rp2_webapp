#ifndef C5_IMG_MGMT_H
#define C5_IMG_MGMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void img_mgmt_status_json(char *dst, size_t cap);

/* Streaming OTA upload API (shares flash writing, delta decoding, and
 * ECDSA P-256 signature verification with MCUmgr SMP image upload).
 * Returns 0 on success, or an SMP MGMT_ERR_* / SMP_GERR(IMG_ERR_*) code. */
int  img_mgmt_stream_begin(uint32_t total_len, const uint8_t *opt_sha32);
int  img_mgmt_stream_feed(const uint8_t *data, size_t len);
int  img_mgmt_stream_finish(uint8_t out_hash[32]);
void img_mgmt_stream_abort(void);

/* Arm the inactive OTA slot for test boot on the next reset. */
int  img_mgmt_arm_inactive(void);

/* Map an img_mgmt error code to a short message and HTTP status (400/409/500). */
const char *img_mgmt_err_str(int rc, int *http_status);

#endif
