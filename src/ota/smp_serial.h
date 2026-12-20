/*
 * Portable MCUmgr Serial Framing (Zephyr / mcumgr / smpmgr compatible) and
 * multiplexed serial line classifier for BTGW UART / USB CDC-ACM transports.
 *
 * Wire format on a shared byte stream (lines terminated by '\n', optional '\r'):
 *   - 0x06 0x09 <base64>\n   MCUmgr serial packet start (first chunk)
 *   - 0x04 0x14 <base64>\n   MCUmgr serial packet continuation chunk
 *   - '{' ... \n             BTGW JSON-RPC request / reply / async event
 *   - anything else          Interactive CLI or raw console logs
 *
 * Inside the reassembled MCUmgr base64 payload:
 *   [be16 total_len] [smp_frame (total_len - 2 bytes)] [be16 crc16_xmodem]
 * where crc16_xmodem (poly 0x1021, init 0x0000) is computed over smp_frame.
 */
#ifndef OTA_SMP_SERIAL_H
#define OTA_SMP_SERIAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ota/smp.h"

/* Standard MCUmgr serial start / continuation 2-byte line prefixes. */
#define SMP_SERIAL_START_0 0x06u
#define SMP_SERIAL_START_1 0x09u
#define SMP_SERIAL_CONT_0  0x04u
#define SMP_SERIAL_CONT_1  0x14u

/* Maximum raw bytes encoded per serial line: 90 raw -> 120 b64 + 2 hdr + 1 '\n' = 123 <= 127. */
#define SMP_SERIAL_LINE_RAW_MAX 90u

/* Decoded raw packet buffer capacity: 2 (len) + SMP_BUF + 2 (crc16). */
#define SMP_SERIAL_RAW_MAX (SMP_BUF + 4u)

typedef enum {
    SMP_SERIAL_LINE_OTHER = 0,     /* CLI command, empty line, or raw log */
    SMP_SERIAL_LINE_JSON  = 1,     /* Starts with '{' (after optional leading spaces) */
    SMP_SERIAL_LINE_SMP_START = 2, /* Starts with 0x06 0x09 */
    SMP_SERIAL_LINE_SMP_CONT  = 3, /* Starts with 0x04 0x14 */
} smp_serial_line_kind_t;

typedef struct {
    uint8_t  raw[SMP_SERIAL_RAW_MAX];
    size_t   len;      /* bytes accumulated into raw[] */
    size_t   expected; /* 2 + total_len once first 2 bytes arrive, else 0 */
    bool     active;
} smp_serial_rx_t;

typedef enum {
    SMP_SERIAL_RX_MORE = 0,  /* valid chunk accepted, waiting for continuation */
    SMP_SERIAL_RX_DONE = 1,  /* complete valid SMP frame ready (CRC-16 verified) */
    SMP_SERIAL_RX_ERR  = -1, /* malformed base64, length overflow, stray cont, or CRC mismatch */
} smp_serial_rx_res_t;

typedef int (*smp_serial_write_fn)(void *ctx, const uint8_t *data, size_t len);

/* CRC-16/XMODEM (ITU-T, poly 0x1021, init 0x0000, no final XOR). */
uint16_t smp_serial_crc16(const uint8_t *data, size_t len);

/* Classify a single '\n'-stripped line (without trailing '\r'/'\n'). */
smp_serial_line_kind_t smp_serial_classify(const uint8_t *line, size_t len);

/* Reset an RX reassembly context. */
void smp_serial_rx_reset(smp_serial_rx_t *rx);

/* Feed one '\n'-stripped line (including its 2-byte 0x06 0x09 or 0x04 0x14 prefix).
 * On SMP_SERIAL_RX_DONE: *frame_out points to the verified SMP frame inside rx->raw
 * (valid until the next feed/reset call) and *frame_len_out holds its byte length. */
smp_serial_rx_res_t smp_serial_rx_feed(smp_serial_rx_t *rx,
                                       const uint8_t *line, size_t len,
                                       const uint8_t **frame_out, size_t *frame_len_out);

/* Encode and emit one complete SMP frame as 1+ standard MCUmgr serial lines
 * via write_fn(). Returns 0 on success, -1 on invalid input or write_fn error. */
int smp_serial_encode(const uint8_t *frame, size_t frame_len,
                      smp_serial_write_fn write_fn, void *ctx);

#endif
