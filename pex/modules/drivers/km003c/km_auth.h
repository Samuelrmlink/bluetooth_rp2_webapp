/* KM003C authentication, MEMORY_READ/WRITE framing, and info-block parsers. */
#ifndef KM_AUTH_H
#define KM_AUTH_H

#include <stddef.h>
#include <stdint.h>

void km_build_memory_read(uint8_t out[36], uint32_t address, uint32_t size, uint8_t tid);
void km_build_streaming_auth(uint8_t out[36], const uint8_t hwid[12], uint8_t tid,
                             uint64_t now_ms, const uint8_t nonce12[12]);

int km_decrypt_memory(const uint8_t *cipher, size_t clen, uint32_t requested,
                      uint8_t *plain, size_t *plen);
int km_parse_streaming_auth_response(const uint8_t *pkt, size_t len, int *auth_level);
int km_validate_memory_confirm(const uint8_t *pkt, size_t len, uint8_t tid,
                               uint32_t address, uint32_t size);

void km_parse_device_info(const uint8_t *block64, char *model, size_t model_cap,
                          char *hw, size_t hw_cap, char *mfg, size_t mfg_cap);
void km_parse_firmware_info(const uint8_t *block64, char *fw, size_t fw_cap,
                            char *date, size_t date_cap);
void km_parse_calibration(const uint8_t *block64, char *serial, size_t serial_cap,
                          char *uuid, size_t uuid_cap);

/* Returns 1 for legacy bootloader (HW < 2.4, e.g. "2.1"),
 * 2 for current bootloader (HW >= 2.4, e.g. "2.4"),
 * 0 if hw_ver is NULL/empty/unparseable. */
int km_hw_gen(const char *hw_ver);

#endif /* KM_AUTH_H */
