#ifndef C5_SMP_UDP_H
#define C5_SMP_UDP_H

#include <stddef.h>
#include <stdint.h>

void smp_udp_start(void);
/* Synchronously execute one raw SMP frame on smp_task (serialized with UDP/BLE).
 * Returns 0 on success (with *rsp_len set), -1 on error, -2 on timeout. */
int smp_exec_sync(const uint8_t *req, size_t req_len,
                  uint8_t *rsp, size_t rsp_cap, size_t *rsp_len,
                  uint32_t timeout_ms);

void img_mgmt_status_json(char *dst, size_t cap);

#endif
