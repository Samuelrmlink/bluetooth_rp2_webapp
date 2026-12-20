/*
 * Espressif ROM SLIP bootloader protocol encoder/decoder (ESP32-C6/C5/S3/ESP32).
 * Freestanding C with zero libc dependencies beyond memcpy/memset.
 */
#include "esp_slip.h"
#include "esp_md5.h"

#if defined(PEX_TARGET_m33) || defined(PEX_TARGET_m0p) || defined(PEX_TARGET_c5) || defined(PEX_TARGET_c6)
#include "pex.h"
#else
#include <string.h>
#endif

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

typedef struct {
    uint8_t *out;
    size_t   cap;
    size_t   len;
    int      err;
} slip_wr_t;

static void slip_wr_raw(slip_wr_t *w, uint8_t b) {
    if (w->err) { return; }
    if (w->len >= w->cap) { w->err = -1; return; }
    w->out[w->len++] = b;
}

static void slip_wr_byte(slip_wr_t *w, uint8_t b) {
    if (b == ESP_SLIP_END) {
        slip_wr_raw(w, ESP_SLIP_ESC);
        slip_wr_raw(w, ESP_SLIP_ESC_END);
    } else if (b == ESP_SLIP_ESC) {
        slip_wr_raw(w, ESP_SLIP_ESC);
        slip_wr_raw(w, ESP_SLIP_ESC_ESC);
    } else {
        slip_wr_raw(w, b);
    }
}

static void slip_wr_bytes(slip_wr_t *w, const uint8_t *src, size_t n) {
    for (size_t i = 0; i < n && !w->err; i++) {
        slip_wr_byte(w, src[i]);
    }
}

int esp_slip_encode(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap) {
    if (!out || (!in && in_len > 0u)) { return -1; }
    slip_wr_t w = { .out = out, .cap = out_cap, .len = 0u, .err = 0 };
    slip_wr_raw(&w, ESP_SLIP_END);
    slip_wr_bytes(&w, in, in_len);
    slip_wr_raw(&w, ESP_SLIP_END);
    return w.err ? -1 : (int)w.len;
}

void esp_slip_dec_init(esp_slip_dec_t *dec, uint8_t *buf, size_t cap) {
    if (!dec) { return; }
    dec->buf = buf;
    dec->cap = cap;
    esp_slip_dec_reset(dec);
}

void esp_slip_dec_reset(esp_slip_dec_t *dec) {
    if (!dec) { return; }
    dec->len = 0u;
    dec->in_frame = 0u;
    dec->esc = 0u;
    dec->overflow = 0u;
}

int esp_slip_dec_feed(esp_slip_dec_t *dec, uint8_t byte) {
    if (!dec || !dec->buf || dec->cap == 0u) { return -1; }

    if (byte == ESP_SLIP_END) {
        if (!dec->in_frame) {
            dec->in_frame = 1u;
            dec->len = 0u;
            dec->esc = 0u;
            dec->overflow = 0u;
            return 0;
        }
        if (dec->len == 0u && !dec->overflow && !dec->esc) {
            /* Consecutive 0xC0 delimiters: stay armed for frame start */
            return 0;
        }
        int bad = (dec->overflow || dec->esc) ? 1 : 0;
        size_t flen = dec->len;
        dec->len = 0u;
        dec->in_frame = 0u;
        dec->esc = 0u;
        dec->overflow = 0u;
        return bad ? -1 : (int)flen;
    }

    if (!dec->in_frame) {
        /* Ignore ROM boot banner text outside SLIP frames */
        return 0;
    }

    if (dec->esc) {
        dec->esc = 0u;
        if (byte == ESP_SLIP_ESC_END) {
            byte = ESP_SLIP_END;
        } else if (byte == ESP_SLIP_ESC_ESC) {
            byte = ESP_SLIP_ESC;
        } else {
            /* Invalid escape sequence: drop until next 0xC0 */
            dec->overflow = 1u;
            return -1;
        }
    } else if (byte == ESP_SLIP_ESC) {
        dec->esc = 1u;
        return 0;
    }

    if (dec->overflow) {
        return 0;
    }
    if (dec->len >= dec->cap) {
        dec->overflow = 1u;
        return -1;
    }
    dec->buf[dec->len++] = byte;
    return 0;
}

uint32_t esp_slip_checksum(const uint8_t *data, size_t len) {
    uint8_t chk = ESP_CHECKSUM_SEED;
    if (data) {
        for (size_t i = 0; i < len; i++) {
            chk ^= data[i];
        }
    }
    return (uint32_t)chk;
}

int esp_slip_build_cmd(uint8_t op, const uint8_t *payload, uint16_t payload_len,
                       uint32_t cksum, uint8_t *out, size_t out_cap) {
    if (!out || (!payload && payload_len > 0u)) { return -1; }
    uint8_t hdr[8];
    hdr[0] = ESP_DIR_REQ;
    hdr[1] = op;
    wr_le16(hdr + 2, payload_len);
    wr_le32(hdr + 4, cksum);

    slip_wr_t w = { .out = out, .cap = out_cap, .len = 0u, .err = 0 };
    slip_wr_raw(&w, ESP_SLIP_END);
    slip_wr_bytes(&w, hdr, sizeof(hdr));
    if (payload_len > 0u) {
        slip_wr_bytes(&w, payload, payload_len);
    }
    slip_wr_raw(&w, ESP_SLIP_END);
    return w.err ? -1 : (int)w.len;
}

int esp_slip_cmd_sync(uint8_t *out, size_t cap) {
    uint8_t payload[36];
    payload[0] = 0x07u;
    payload[1] = 0x07u;
    payload[2] = 0x12u;
    payload[3] = 0x20u;
    memset(payload + 4, 0x55, 32u);
    return esp_slip_build_cmd(ESP_CMD_SYNC, payload, sizeof(payload), 0u, out, cap);
}

int esp_slip_cmd_spi_attach(uint8_t *out, size_t cap) {
    uint8_t payload[8];
    memset(payload, 0, sizeof(payload));
    return esp_slip_build_cmd(ESP_CMD_SPI_ATTACH, payload, sizeof(payload), 0u, out, cap);
}

int esp_slip_cmd_change_baud(uint32_t new_baud, uint32_t old_baud,
                             uint8_t *out, size_t cap) {
    uint8_t payload[8];
    wr_le32(payload, new_baud);
    wr_le32(payload + 4, old_baud);
    return esp_slip_build_cmd(ESP_CMD_CHANGE_BAUDRATE, payload, sizeof(payload), 0u, out, cap);
}

static int build_flash_begin_common(uint8_t op, uint32_t size, uint32_t num_blocks,
                                    uint32_t block_size, uint32_t offset,
                                    uint32_t encrypted, uint8_t *out, size_t cap) {
    uint8_t payload[20];
    wr_le32(payload + 0,  size);
    wr_le32(payload + 4,  num_blocks);
    wr_le32(payload + 8,  block_size);
    wr_le32(payload + 12, offset);
    wr_le32(payload + 16, encrypted);
    return esp_slip_build_cmd(op, payload, sizeof(payload), 0u, out, cap);
}

int esp_slip_cmd_flash_begin(uint32_t erase_size, uint32_t num_blocks,
                             uint32_t block_size, uint32_t offset,
                             uint32_t encrypted, uint8_t *out, size_t cap) {
    return build_flash_begin_common(ESP_CMD_FLASH_BEGIN, erase_size, num_blocks,
                                    block_size, offset, encrypted, out, cap);
}

int esp_slip_cmd_flash_defl_begin(uint32_t uncompressed_size, uint32_t num_blocks,
                                  uint32_t block_size, uint32_t offset,
                                  uint32_t encrypted, uint8_t *out, size_t cap) {
    return build_flash_begin_common(ESP_CMD_FLASH_DEFL_BEGIN, uncompressed_size, num_blocks,
                                    block_size, offset, encrypted, out, cap);
}

static int build_flash_data_common(uint8_t op, const uint8_t *data, uint32_t data_len,
                                   uint32_t send_len, uint32_t seq,
                                   uint8_t *out, size_t cap) {
    if (!out || (!data && data_len > 0u) || send_len < data_len || send_len > 65500u) {
        return -1;
    }
    uint32_t cksum = esp_slip_checksum(data, data_len);
    uint32_t pad = send_len - data_len;
    if ((pad & 1u) != 0u) {
        cksum ^= 0xFFu;
    }

    uint8_t hdr[8];
    hdr[0] = ESP_DIR_REQ;
    hdr[1] = op;
    wr_le16(hdr + 2, (uint16_t)(16u + send_len));
    wr_le32(hdr + 4, cksum);

    uint8_t sub[16];
    wr_le32(sub + 0,  send_len);
    wr_le32(sub + 4,  seq);
    wr_le32(sub + 8,  0u);
    wr_le32(sub + 12, 0u);

    slip_wr_t w = { .out = out, .cap = cap, .len = 0u, .err = 0 };
    slip_wr_raw(&w, ESP_SLIP_END);
    slip_wr_bytes(&w, hdr, sizeof(hdr));
    slip_wr_bytes(&w, sub, sizeof(sub));
    slip_wr_bytes(&w, data, data_len);
    for (uint32_t i = 0; i < pad && !w.err; i++) {
        slip_wr_byte(&w, 0xFFu);
    }
    slip_wr_raw(&w, ESP_SLIP_END);
    return w.err ? -1 : (int)w.len;
}

int esp_slip_cmd_flash_data(const uint8_t *data, uint32_t data_len,
                            uint32_t block_size, uint32_t seq,
                            uint8_t *out, size_t cap) {
    return build_flash_data_common(ESP_CMD_FLASH_DATA, data, data_len, block_size, seq, out, cap);
}

int esp_slip_cmd_flash_defl_data(const uint8_t *data, uint32_t data_len,
                                 uint32_t seq, uint8_t *out, size_t cap) {
    return build_flash_data_common(ESP_CMD_FLASH_DEFL_DATA, data, data_len, data_len, seq, out, cap);
}

int esp_slip_cmd_flash_end(uint32_t stay_in_loader, uint8_t *out, size_t cap) {
    uint8_t payload[4];
    wr_le32(payload, stay_in_loader);
    return esp_slip_build_cmd(ESP_CMD_FLASH_END, payload, sizeof(payload), 0u, out, cap);
}

int esp_slip_cmd_flash_defl_end(uint32_t stay_in_loader, uint8_t *out, size_t cap) {
    uint8_t payload[4];
    wr_le32(payload, stay_in_loader);
    return esp_slip_build_cmd(ESP_CMD_FLASH_DEFL_END, payload, sizeof(payload), 0u, out, cap);
}

int esp_slip_cmd_spi_flash_md5(uint32_t offset, uint32_t size,
                               uint8_t *out, size_t cap) {
    uint8_t payload[16];
    wr_le32(payload + 0,  offset);
    wr_le32(payload + 4,  size);
    wr_le32(payload + 8,  0u);
    wr_le32(payload + 12, 0u);
    return esp_slip_build_cmd(ESP_CMD_SPI_FLASH_MD5, payload, sizeof(payload), 0u, out, cap);
}

int esp_slip_parse_resp(const uint8_t *pkt, size_t len, esp_slip_resp_t *out) {
    if (!pkt || !out || len < 10u) { return -1; }
    if (pkt[0] != ESP_DIR_RESP) { return -1; }

    uint16_t size = rd_le16(pkt + 2);
    if (size < 2u || (size_t)(8u + size) > len) {
        return -1;
    }

    const uint8_t *body = pkt + 8u;
    memset(out, 0, sizeof(*out));
    out->op    = pkt[1];
    out->size  = size;
    out->value = rd_le32(pkt + 4);
    out->body  = body;

    /*
     * ROM bootloaders (ESP32 / S2 / S3 / C3 / C6 / C5) append a 4-byte status
     * tail [status, err, 0, 0]; stub flashers append a 2-byte tail [status, err].
     * For SPI_FLASH_MD5: 36 = 32 hex + 4 status, 34 = 32 hex + 2 status,
     * 20 = 16 bin + 4 status, 18 = 16 bin + 2 status.
     */
    if (size == 2u || size == 18u || size == 34u) {
        out->status_len = 2u;
        out->body_len   = (uint16_t)(size - 2u);
        out->status     = body[size - 2u];
        out->err        = body[size - 1u];
    } else if (size >= 4u) {
        out->status_len = 4u;
        out->body_len   = (uint16_t)(size - 4u);
        out->status     = body[size - 4u];
        out->err        = body[size - 3u];
    } else {
        out->status_len = 2u;
        out->body_len   = (uint16_t)(size - 2u);
        out->status     = body[size - 2u];
        out->err        = body[size - 1u];
    }
    return 0;
}

int esp_slip_parse_md5_resp(const esp_slip_resp_t *resp, uint8_t md5_out[16]) {
    if (!resp || !md5_out || resp->op != ESP_CMD_SPI_FLASH_MD5) { return -1; }
    if (resp->status != 0u || !resp->body) { return -1; }

    if (resp->body_len == 32u) {
        /* Standard Espressif ROM: 32 lowercase ASCII hex chars */
        char tmp[33];
        memcpy(tmp, resp->body, 32u);
        tmp[32] = '\0';
        return esp_md5_parse_hex(tmp, md5_out);
    }
    if (resp->body_len == 16u) {
        /* Stub flasher: 16 raw digest bytes */
        memcpy(md5_out, resp->body, 16u);
        return 0;
    }
    return -1;
}

const char *esp_slip_err_str(uint8_t rom_err) {
    switch (rom_err) {
    case 0x00u: return "ok";
    case 0x05u: return "invalid message";
    case 0x06u: return "failed to act";
    case 0x07u: return "invalid crc";
    case 0x08u: return "flash write error";
    case 0x09u: return "flash read error";
    case 0x0Au: return "flash read length error";
    case 0x0Bu: return "deflate error";
    default:    return "rom error";
    }
}
