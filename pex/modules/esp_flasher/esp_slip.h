#ifndef ESP_FLASHER_ESP_SLIP_H
#define ESP_FLASHER_ESP_SLIP_H

#include <stddef.h>
#include <stdint.h>

/* SLIP framing constants */
#define ESP_SLIP_END      0xC0u
#define ESP_SLIP_ESC      0xDBu
#define ESP_SLIP_ESC_END  0xDCu
#define ESP_SLIP_ESC_ESC  0xDDu

/* Espressif ROM bootloader packet direction */
#define ESP_DIR_REQ       0x00u
#define ESP_DIR_RESP      0x01u

/* Espressif ROM bootloader opcodes */
#define ESP_CMD_FLASH_BEGIN       0x02u
#define ESP_CMD_FLASH_DATA        0x03u
#define ESP_CMD_FLASH_END         0x04u
#define ESP_CMD_SYNC              0x08u
#define ESP_CMD_SPI_ATTACH        0x0Du
#define ESP_CMD_CHANGE_BAUDRATE   0x0Fu
#define ESP_CMD_FLASH_DEFL_BEGIN  0x10u
#define ESP_CMD_FLASH_DEFL_DATA   0x11u
#define ESP_CMD_FLASH_DEFL_END    0x12u
#define ESP_CMD_SPI_FLASH_MD5     0x13u

/* XOR checksum initial seed */
#define ESP_CHECKSUM_SEED         0xEFu

/* Default uncompressed/compressed write block sizes (4 KB fast + 1 KB fallback) */
#define ESP_FLASH_BLOCK_DEFAULT   4096u
#define ESP_FLASH_BLOCK_FALLBACK  1024u
#define ESP_FLASH_BLOCK_MAX       4096u

/* Worst-case SLIP-encoded frame size for a 1024 B or 4096 B FLASH_DATA block:
 * 2 * (8 header + 16 subheader + block_size) + 2 delimiters */
#define ESP_SLIP_TX_BUF_SIZE(blk) (2u * (24u + (blk)) + 2u)

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    uint8_t  in_frame;
    uint8_t  esc;
    uint8_t  overflow;
} esp_slip_dec_t;

typedef struct {
    uint8_t        op;
    uint16_t       size;
    uint32_t       value;
    uint8_t        status;     /* 0 = OK, non-zero = ROM error */
    uint8_t        err;        /* ROM error code when status != 0 */
    uint8_t        status_len; /* 2 or 4 */
    const uint8_t *body;       /* raw response body (length = size) */
    uint16_t       body_len;   /* data length excluding status tail */
} esp_slip_resp_t;

/* Pure SLIP codec */
int  esp_slip_encode(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap);
void esp_slip_dec_init(esp_slip_dec_t *dec, uint8_t *buf, size_t cap);
void esp_slip_dec_reset(esp_slip_dec_t *dec);
/* Feed one byte; returns >0 (frame len in dec->buf) when frame ends, 0 if
 * incomplete, or <0 on framing/overflow error. */
int  esp_slip_dec_feed(esp_slip_dec_t *dec, uint8_t byte);

/* Espressif XOR checksum (seed 0xEF) */
uint32_t esp_slip_checksum(const uint8_t *data, size_t len);

/* Generic SLIP-encoded command packet builder */
int esp_slip_build_cmd(uint8_t op, const uint8_t *payload, uint16_t payload_len,
                       uint32_t cksum, uint8_t *out, size_t out_cap);

/* ROM bootloader command builders (write SLIP-framed packet into out) */
int esp_slip_cmd_sync(uint8_t *out, size_t cap);
int esp_slip_cmd_spi_attach(uint8_t *out, size_t cap);
int esp_slip_cmd_change_baud(uint32_t new_baud, uint32_t old_baud,
                             uint8_t *out, size_t cap);
int esp_slip_cmd_flash_begin(uint32_t erase_size, uint32_t num_blocks,
                             uint32_t block_size, uint32_t offset,
                             uint32_t encrypted, uint8_t *out, size_t cap);
int esp_slip_cmd_flash_data(const uint8_t *data, uint32_t data_len,
                            uint32_t block_size, uint32_t seq,
                            uint8_t *out, size_t cap);
int esp_slip_cmd_flash_end(uint32_t stay_in_loader, uint8_t *out, size_t cap);
int esp_slip_cmd_flash_defl_begin(uint32_t uncompressed_size, uint32_t num_blocks,
                                  uint32_t block_size, uint32_t offset,
                                  uint32_t encrypted, uint8_t *out, size_t cap);
int esp_slip_cmd_flash_defl_data(const uint8_t *data, uint32_t data_len,
                                 uint32_t seq, uint8_t *out, size_t cap);
int esp_slip_cmd_flash_defl_end(uint32_t stay_in_loader, uint8_t *out, size_t cap);
int esp_slip_cmd_spi_flash_md5(uint32_t offset, uint32_t size,
                               uint8_t *out, size_t cap);

/* ROM bootloader response parsers */
int         esp_slip_parse_resp(const uint8_t *pkt, size_t len, esp_slip_resp_t *out);
int         esp_slip_parse_md5_resp(const esp_slip_resp_t *resp, uint8_t md5_out[16]);
const char *esp_slip_err_str(uint8_t rom_err);

#endif /* ESP_FLASHER_ESP_SLIP_H */
