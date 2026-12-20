/* KM003C authentication & memory-block parsers.
 * Portable freestanding C (no pico-sdk / OS dependencies). */
#include "km_auth.h"
#include "km_crypto.h"
#include "km_packet.h"
#include "km_wire.h"

#include <string.h>

static void extract_cstr(const uint8_t *data, size_t start, size_t end, char *out, size_t cap) {
    size_t n = 0;
    if (end > 64u) {
        end = 64u;
    }
    if (start >= end || cap == 0u) {
        if (cap) {
            out[0] = '\0';
        }
        return;
    }
    while (start + n < end && data[start + n] && n + 1u < cap) {
        out[n] = (char)data[start + n];
        n++;
    }
    out[n] = '\0';
    while (n > 0u && out[n - 1u] == ' ') {
        out[--n] = '\0';
    }
}

void km_build_memory_read(uint8_t out[36], uint32_t address, uint32_t size, uint8_t tid) {
    uint8_t plain[32];
    uint32_t crc;
    memset(plain, 0xFF, sizeof(plain));
    km_put_u32le(plain + 0, address);
    km_put_u32le(plain + 4, size);
    km_put_u32le(plain + 8, 0xFFFFFFFFu);
    crc = km_crc32(plain, 12u);
    km_put_u32le(plain + 12, crc);
    km_aes_ecb(KM_KEY_MEMORY, plain, 32u, 1);
    out[0] = (uint8_t)KM_PKT_MEMORY_READ;
    out[1] = tid;
    out[2] = 0x01u;
    out[3] = 0x01u;
    memcpy(out + 4, plain, 32u);
}

void km_build_streaming_auth(uint8_t out[36], const uint8_t hwid[12], uint8_t tid,
                             uint64_t now_ms, const uint8_t nonce12[12]) {
    uint8_t plain[32];
    memset(plain, 0, sizeof(plain));
    km_put_u64le(plain + 0, now_ms);
    memcpy(plain + 8, hwid, 12u);
    if (nonce12) {
        memcpy(plain + 20, nonce12, 12u);
    }
    km_aes_ecb(KM_KEY_STREAM_ENC, plain, 32u, 1);
    out[0] = (uint8_t)KM_PKT_STREAMING_AUTH;
    out[1] = tid;
    out[2] = 0x00u;
    out[3] = 0x02u;
    memcpy(out + 4, plain, 32u);
}

int km_decrypt_memory(const uint8_t *cipher, size_t clen, uint32_t requested,
                      uint8_t *plain, size_t *plen) {
    size_t expected = ((size_t)requested + 15u) & ~15u;
    if (clen != expected || expected == 0u) {
        return -1;
    }
    if (plain != cipher) {
        memcpy(plain, cipher, clen);
    }
    km_aes_ecb(KM_KEY_MEMORY, plain, clen, 0);
    if (plen) {
        *plen = requested;
    }
    return 0;
}

int km_parse_streaming_auth_response(const uint8_t *pkt, size_t len, int *auth_level) {
    uint8_t type, id;
    uint16_t attr;
    int reserved;
    if (len < 36u) {
        return -1;
    }
    type = (uint8_t)(pkt[0] & 0x7fu);
    if (type != KM_PKT_STREAMING_AUTH) {
        return -1;
    }
    id = pkt[1];
    reserved = (pkt[0] >> 7) & 1;
    attr = (uint16_t)((uint16_t)pkt[2] | ((uint16_t)pkt[3] << 8));
    if (reserved || id != 0u || (attr & 1u) == 0u) {
        return -1;
    }
    if (auth_level) {
        *auth_level = (int)((attr >> 1) & 0x3u);
    }
    return 0;
}

int km_validate_memory_confirm(const uint8_t *pkt, size_t len, uint8_t tid,
                               uint32_t address, uint32_t size) {
    uint32_t a, s, magic, crc, expect;
    if (len < 20u) {
        return -1;
    }
    if ((pkt[0] & 0x7fu) != KM_PKT_MEMORY_READ || pkt[1] != tid) {
        return -1;
    }
    if (len - 4u != 16u) {
        return -1;
    }
    a = km_u32le(pkt + 4);
    s = km_u32le(pkt + 8);
    magic = km_u32le(pkt + 12);
    crc = km_u32le(pkt + 16);
    expect = km_crc32(pkt + 4, 12u);
    if (a != address || s != size || magic != 0xFFFFFFFFu || crc != expect) {
        return -1;
    }
    return 0;
}

void km_parse_device_info(const uint8_t *block64, char *model, size_t model_cap,
                          char *hw, size_t hw_cap, char *mfg, size_t mfg_cap) {
    extract_cstr(block64, 0x10u, 0x1Cu, model, model_cap);
    extract_cstr(block64, 0x1Cu, 0x28u, hw, hw_cap);
    extract_cstr(block64, 0x28u, 0x40u, mfg, mfg_cap);
}

void km_parse_firmware_info(const uint8_t *block64, char *fw, size_t fw_cap,
                            char *date, size_t date_cap) {
    uint32_t magic = km_u32le(block64);
    if (magic == 0xFFFFFFFFu) {
        if (fw_cap) {
            fw[0] = '\0';
        }
        if (date_cap) {
            date[0] = '\0';
        }
        return;
    }
    extract_cstr(block64, 0x1Cu, 0x28u, fw, fw_cap);
    extract_cstr(block64, 0x28u, 0x34u, date, date_cap);
}

void km_parse_calibration(const uint8_t *block64, char *serial, size_t serial_cap,
                          char *uuid, size_t uuid_cap) {
    extract_cstr(block64, 0x00u, 0x07u, serial, serial_cap);
    extract_cstr(block64, 0x07u, 0x27u, uuid, uuid_cap);
}

int km_hw_gen(const char *hw_ver) {
    if (!hw_ver || hw_ver[0] < '0' || hw_ver[0] > '9') {
        return 0;
    }
    unsigned maj = 0, min = 0;
    const char *p = hw_ver;
    while (*p >= '0' && *p <= '9') {
        maj = maj * 10u + (unsigned)(*p - '0');
        p++;
    }
    if (*p != '.') {
        return 0;
    }
    p++;
    if (*p < '0' || *p > '9') {
        return 0;
    }
    while (*p >= '0' && *p <= '9') {
        min = min * 10u + (unsigned)(*p - '0');
        p++;
    }
    return (maj * 100u + min >= 204u) ? 2 : 1;
}
