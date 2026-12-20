#include "ota/smp_serial.h"
#include "net/ws_link.h"

#include <string.h>

uint16_t smp_serial_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = 0x0000u;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000u) crc = (uint16_t)((crc << 1) ^ 0x1021u);
            else crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

smp_serial_line_kind_t smp_serial_classify(const uint8_t *line, size_t len) {
    if (!line || len == 0) return SMP_SERIAL_LINE_OTHER;
    if (len >= 2) {
        if (line[0] == SMP_SERIAL_START_0 && line[1] == SMP_SERIAL_START_1)
            return SMP_SERIAL_LINE_SMP_START;
        if (line[0] == SMP_SERIAL_CONT_0 && line[1] == SMP_SERIAL_CONT_1)
            return SMP_SERIAL_LINE_SMP_CONT;
    }
    size_t i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
    if (i < len && line[i] == '{') return SMP_SERIAL_LINE_JSON;
    return SMP_SERIAL_LINE_OTHER;
}

void smp_serial_rx_reset(smp_serial_rx_t *rx) {
    if (!rx) return;
    rx->len = 0;
    rx->expected = 0;
    rx->active = false;
}

smp_serial_rx_res_t smp_serial_rx_feed(smp_serial_rx_t *rx,
                                       const uint8_t *line, size_t len,
                                       const uint8_t **frame_out, size_t *frame_len_out) {
    if (frame_out) *frame_out = NULL;
    if (frame_len_out) *frame_len_out = 0;
    if (!rx || !line || len < 2) return SMP_SERIAL_RX_ERR;

    /* Trim any trailing '\r' or '\n' if caller left them on. */
    while (len > 2 && (line[len - 1] == '\r' || line[len - 1] == '\n')) len--;

    smp_serial_line_kind_t kind = smp_serial_classify(line, len);
    if (kind == SMP_SERIAL_LINE_SMP_START) {
        smp_serial_rx_reset(rx);
        rx->active = true;
    } else if (kind == SMP_SERIAL_LINE_SMP_CONT) {
        if (!rx->active) return SMP_SERIAL_RX_ERR;
    } else {
        return SMP_SERIAL_RX_ERR;
    }

    const char *b64 = (const char *)(line + 2);
    size_t b64_len = len - 2;
    if (b64_len == 0) {
        smp_serial_rx_reset(rx);
        return SMP_SERIAL_RX_ERR;
    }

    int dec = ws_b64_decode(b64, b64_len, rx->raw + rx->len, sizeof(rx->raw) - rx->len);
    if (dec <= 0) {
        smp_serial_rx_reset(rx);
        return SMP_SERIAL_RX_ERR;
    }
    rx->len += (size_t)dec;

    if (rx->expected == 0 && rx->len >= 2) {
        uint16_t total = (uint16_t)(((uint16_t)rx->raw[0] << 8) | rx->raw[1]);
        /* Minimum payload is 8-byte SMP header + 2-byte CRC = 10; max SMP_BUF + 2. */
        if (total < 10u || (size_t)total > (SMP_BUF + 2u)) {
            smp_serial_rx_reset(rx);
            return SMP_SERIAL_RX_ERR;
        }
        rx->expected = 2u + (size_t)total;
    }

    if (rx->expected == 0) return SMP_SERIAL_RX_MORE;

    if (rx->len > rx->expected) {
        /* Some transmitters pad the final base64 block only up to expected; reject
         * genuinely over-length packets while tolerating 0 extra bytes. */
        smp_serial_rx_reset(rx);
        return SMP_SERIAL_RX_ERR;
    }

    if (rx->len < rx->expected) return SMP_SERIAL_RX_MORE;

    /* Complete packet received: verify CRC-16/XMODEM over SMP frame bytes. */
    size_t flen = rx->expected - 4u;
    const uint8_t *frame = rx->raw + 2u;
    uint16_t got_crc = (uint16_t)(((uint16_t)rx->raw[rx->expected - 2u] << 8) |
                                   rx->raw[rx->expected - 1u]);
    uint16_t want_crc = smp_serial_crc16(frame, flen);
    rx->active = false;
    rx->len = 0;
    rx->expected = 0;

    if (got_crc != want_crc) return SMP_SERIAL_RX_ERR;

    if (frame_out) *frame_out = frame;
    if (frame_len_out) *frame_len_out = flen;
    return SMP_SERIAL_RX_DONE;
}

int smp_serial_encode(const uint8_t *frame, size_t frame_len,
                      smp_serial_write_fn write_fn, void *ctx) {
    if (!frame || !write_fn || frame_len < 8u || frame_len > SMP_BUF) return -1;

    uint16_t total = (uint16_t)(frame_len + 2u);
    uint16_t crc = smp_serial_crc16(frame, frame_len);
    size_t wire_len = 2u + frame_len + 2u;

    /* Assemble one slice of up to SMP_SERIAL_LINE_RAW_MAX (90) bytes at a time
     * directly from [len_be16 | frame | crc_be16] — zero big stack buffer! */
    uint8_t slice[SMP_SERIAL_LINE_RAW_MAX];
    uint8_t line[2u + ((SMP_SERIAL_LINE_RAW_MAX + 2u) / 3u) * 4u + 2u];
    uint8_t hdr[2] = { (uint8_t)(total >> 8), (uint8_t)(total & 0xffu) };
    uint8_t trl[2] = { (uint8_t)(crc >> 8), (uint8_t)(crc & 0xffu) };

    size_t off = 0;
    bool first = true;
    while (off < wire_len) {
        size_t chunk = wire_len - off;
        if (chunk > SMP_SERIAL_LINE_RAW_MAX) chunk = SMP_SERIAL_LINE_RAW_MAX;
        for (size_t i = 0; i < chunk; i++) {
            size_t p = off + i;
            if (p < 2u) slice[i] = hdr[p];
            else if (p < 2u + frame_len) slice[i] = frame[p - 2u];
            else slice[i] = trl[p - 2u - frame_len];
        }
        line[0] = first ? (uint8_t)SMP_SERIAL_START_0 : (uint8_t)SMP_SERIAL_CONT_0;
        line[1] = first ? (uint8_t)SMP_SERIAL_START_1 : (uint8_t)SMP_SERIAL_CONT_1;
        size_t b64_n = ws_b64_encode(slice, chunk, (char *)(line + 2u), sizeof(line) - 3u);
        if (b64_n == 0) return -1;
        line[2u + b64_n] = '\n';
        if (write_fn(ctx, line, 2u + b64_n + 1u) != 0) return -1;
        off += chunk;
        first = false;
    }
    return 0;
}
