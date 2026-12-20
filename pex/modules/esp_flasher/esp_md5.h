#ifndef ESP_MD5_H
#define ESP_MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[4];
    uint64_t count_bytes;
    uint8_t  buf[64];
} esp_md5_ctx_t;

void esp_md5_init(esp_md5_ctx_t *ctx);
void esp_md5_update(esp_md5_ctx_t *ctx, const uint8_t *data, size_t len);
void esp_md5_final(esp_md5_ctx_t *ctx, uint8_t digest[16]);
void esp_md5_hex(const uint8_t digest[16], char out[33]);
int  esp_md5_parse_hex(const char *hex, uint8_t out[16]);

#endif /* ESP_MD5_H */
