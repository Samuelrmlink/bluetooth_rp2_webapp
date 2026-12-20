/*
 * Host unit tests for src/ota/smp_serial.c (MCUmgr serial framing + CRC-16 +
 * multiplexed line classifier).
 */
#include "ota/smp_serial.h"
#include "net/ws_link.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define EXPECT(cond, msg) do { \
    checks++; \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); failures++; } \
} while (0)

typedef struct {
    uint8_t buf[4096];
    size_t  len;
    int     lines;
    size_t  max_line;
} sink_t;

static int sink_write(void *ctx, const uint8_t *data, size_t len) {
    sink_t *s = (sink_t *)ctx;
    if (s->len + len > sizeof(s->buf)) return -1;
    memcpy(s->buf + s->len, data, len);
    s->len += len;
    s->lines++;
    if (len > s->max_line) s->max_line = len;
    return 0;
}

static void roundtrip(const uint8_t *frame, size_t flen, const char *label) {
    sink_t s = {0};
    EXPECT(smp_serial_encode(frame, flen, sink_write, &s) == 0, label);
    EXPECT(s.max_line <= 127u, "every MCUmgr serial line <= 127 bytes");
    EXPECT(s.lines >= 1, "at least one line emitted");

    smp_serial_rx_t rx;
    smp_serial_rx_reset(&rx);
    const uint8_t *out = NULL;
    size_t out_len = 0;
    smp_serial_rx_res_t res = SMP_SERIAL_RX_ERR;

    size_t pos = 0;
    int line_idx = 0;
    while (pos < s.len) {
        uint8_t *nl = (uint8_t *)memchr(s.buf + pos, '\n', s.len - pos);
        EXPECT(nl != NULL, "line ends with LF");
        size_t llen = (size_t)(nl - (s.buf + pos));
        smp_serial_line_kind_t k = smp_serial_classify(s.buf + pos, llen);
        EXPECT(k == (line_idx == 0 ? SMP_SERIAL_LINE_SMP_START : SMP_SERIAL_LINE_SMP_CONT),
               "correct start/cont line prefix");
        res = smp_serial_rx_feed(&rx, s.buf + pos, llen, &out, &out_len);
        pos = (size_t)(nl - s.buf) + 1u;
        line_idx++;
        if (pos < s.len) EXPECT(res == SMP_SERIAL_RX_MORE, "intermediate chunk returns MORE");
    }
    EXPECT(res == SMP_SERIAL_RX_DONE, "final chunk returns DONE");
    EXPECT(out != NULL && out_len == flen && memcmp(out, frame, flen) == 0, "decoded frame matches");
}

int main(void) {
    /* 1. Standard CRC-16/XMODEM check vector: "123456789" -> 0x31C3 */
    EXPECT(smp_serial_crc16((const uint8_t *)"123456789", 9) == 0x31C3u,
           "CRC-16/XMODEM standard test vector 0x31C3");

    /* 2. Line classifier */
    EXPECT(smp_serial_classify((const uint8_t *)"{\"id\":1,\"op\":\"sys.info\"}", 24) == SMP_SERIAL_LINE_JSON,
           "classify JSON line");
    EXPECT(smp_serial_classify((const uint8_t *)"  {\"evt\":\"tel\"}", 15) == SMP_SERIAL_LINE_JSON,
           "classify indented JSON line");
    EXPECT(smp_serial_classify((const uint8_t *)"wifi status", 11) == SMP_SERIAL_LINE_OTHER,
           "classify CLI line");
    EXPECT(smp_serial_classify((const uint8_t *)"I (123) wifi: ok", 16) == SMP_SERIAL_LINE_OTHER,
           "classify ESP_LOG line");

    /* 3. Small single-line frame (12 bytes) */
    uint8_t small[12] = { 0x08, 0x00, 0x00, 0x04, 0x00, 0x00, 0x01, 0x00, 0xa1, 0x61, 'd', 0x00 };
    roundtrip(small, sizeof small, "encode 12-byte single-line SMP frame");

    /* 4. Exact max SMP_BUF (1600 bytes -> multi-line 18 chunks) */
    uint8_t big[SMP_BUF];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
    big[0] = 0x0a; big[1] = 0x00;
    big[2] = (uint8_t)((SMP_BUF - 8u) >> 8);
    big[3] = (uint8_t)((SMP_BUF - 8u) & 0xffu);
    roundtrip(big, sizeof big, "encode 1600-byte multi-line SMP frame");

    /* 5. Corrupt CRC rejected cleanly, then next valid frame recovers */
    sink_t s = {0};
    EXPECT(smp_serial_encode(small, sizeof small, sink_write, &s) == 0, "encode for CRC corruption test");
    /* Flip a base64 char inside the encoded payload */
    s.buf[10] = (s.buf[10] == 'A') ? 'B' : 'A';
    smp_serial_rx_t rx;
    smp_serial_rx_reset(&rx);
    const uint8_t *out = NULL;
    size_t out_len = 0;
    EXPECT(smp_serial_rx_feed(&rx, s.buf, s.len - 1u, &out, &out_len) == SMP_SERIAL_RX_ERR,
           "corrupted CRC rejected");

    /* 6. Stray continuation line rejected */
    const uint8_t stray[] = { 0x04, 0x14, 'A', 'A', 'A', 'A' };
    EXPECT(smp_serial_rx_feed(&rx, stray, sizeof stray, &out, &out_len) == SMP_SERIAL_RX_ERR,
           "stray continuation rejected");

    /* 7. Oversize declared length rejected (> SMP_BUF + 2) */
    uint8_t ovf_raw[12] = { 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t ovf_line[32];
    ovf_line[0] = SMP_SERIAL_START_0; ovf_line[1] = SMP_SERIAL_START_1;
    size_t b64n = ws_b64_encode(ovf_raw, sizeof ovf_raw, (char *)(ovf_line + 2), sizeof ovf_line - 2);
    EXPECT(smp_serial_rx_feed(&rx, ovf_line, 2 + b64n, &out, &out_len) == SMP_SERIAL_RX_ERR,
           "oversize declared packet length rejected");

    /* 8. Valid frame right after errors succeeds cleanly */
    roundtrip(small, sizeof small, "valid frame after errors succeeds");

    /* 9. Reject short (<8 B) or oversize (>SMP_BUF) on encode */
    EXPECT(smp_serial_encode(small, 7, sink_write, &s) == -1, "encode rejects <8 B frame");
    EXPECT(smp_serial_encode(big, SMP_BUF + 1u, sink_write, &s) == -1, "encode rejects >SMP_BUF frame");

    printf("smp_serial_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
