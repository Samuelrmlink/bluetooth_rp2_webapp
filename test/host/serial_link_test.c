/*
 * Host regression tests for the REAL src/net/serial_link.c with both
 * CONFIG_SERIAL_USB_CDC=1 and CONFIG_SERIAL_UART=1 enabled.
 *
 * Verifies:
 *   1. USB CDC-ACM TX stall (>3 s) with DTR stuck high deactivates the pipe.
 *   2. USB CDC-ACM RX inactivity (>45 s) with DTR stuck high deactivates the pipe.
 *   3. Hardware UART unplugged cable (no flow control, no RX >45 s) deactivates.
 *   4. Hardware UART stuck CTS / full TX FIFO never blocks core0 (non-blocking
 *      2048 B ring) and deactivates after >3 s stall.
 *   5. Dead USB CDC never interrupts streaming to a healthy Hardware UART (and
 *      vice versa), and fresh incoming RX immediately revives either port.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "pico/time.h"
#include "tusb.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#include "api/api.h"
#include "api/topic_mask.h"
#include "net/peer_fwd.h"
#include "net/pipe_health.h"
#include "net/serial_link.h"

static int g_checks = 0;
static int g_failed = 0;

#define CHECK(cond, msg) do {                                            \
    g_checks++;                                                          \
    if (!(cond)) {                                                       \
        fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, (msg));   \
        g_failed++;                                                      \
    }                                                                    \
} while (0)

uint32_t g_ser_now_ms = 1000;
irq_handler_t g_uart_irq_fn = NULL;

static uart_inst_t g_u0 = 0;
static uart_inst_t g_u1 = 1;
uart_inst_t *uart0 = &g_u0;
uart_inst_t *uart1 = &g_u1;

/* ---- TinyUSB CDC stub ---- */
static bool     g_cdc_ready = true;
static bool     g_cdc_conn  = true;
static uint32_t g_cdc_tx_avail = 1024;
static char     g_cdc_rx_buf[2048];
static size_t   g_cdc_rx_len = 0;
static size_t   g_cdc_rx_pos = 0;
static char     g_cdc_tx_log[8192];
static size_t   g_cdc_tx_len = 0;

static void cdc_inject_rx(const char *s) {
    size_t n = strlen(s);
    if (g_cdc_rx_pos == g_cdc_rx_len) { g_cdc_rx_pos = 0; g_cdc_rx_len = 0; }
    if (g_cdc_rx_len + n <= sizeof g_cdc_rx_buf) {
        memcpy(g_cdc_rx_buf + g_cdc_rx_len, s, n);
        g_cdc_rx_len += n;
    }
}

bool tud_cdc_n_ready(uint8_t itf) { (void)itf; return g_cdc_ready; }
bool tud_cdc_n_connected(uint8_t itf) { (void)itf; return g_cdc_conn; }
uint32_t tud_cdc_n_available(uint8_t itf) {
    (void)itf;
    return (uint32_t)(g_cdc_rx_len - g_cdc_rx_pos);
}
uint32_t tud_cdc_n_read(uint8_t itf, void *buf, uint32_t bufsize) {
    (void)itf;
    size_t rem = g_cdc_rx_len - g_cdc_rx_pos;
    uint32_t n = (rem < bufsize) ? (uint32_t)rem : bufsize;
    if (n) {
        memcpy(buf, g_cdc_rx_buf + g_cdc_rx_pos, n);
        g_cdc_rx_pos += n;
    }
    return n;
}
uint32_t tud_cdc_n_write_available(uint8_t itf) { (void)itf; return g_cdc_tx_avail; }
uint32_t tud_cdc_n_write(uint8_t itf, const void *buf, uint32_t bufsize) {
    (void)itf;
    uint32_t n = bufsize <= g_cdc_tx_avail ? bufsize : g_cdc_tx_avail;
    if (g_cdc_tx_len + n < sizeof g_cdc_tx_log) {
        memcpy(g_cdc_tx_log + g_cdc_tx_len, buf, n);
        g_cdc_tx_len += n;
        g_cdc_tx_log[g_cdc_tx_len] = '\0';
    }
    return n;
}
uint32_t tud_cdc_n_write_char(uint8_t itf, char ch) {
    return tud_cdc_n_write(itf, &ch, 1);
}
uint32_t tud_cdc_n_write_flush(uint8_t itf) { (void)itf; return 0; }
void tud_task(void) { g_ser_now_ms += 1; }

/* ---- Hardware UART stub ---- */
static bool   g_uart_writable = true;
static char   g_uart_rx_buf[2048];
static size_t g_uart_rx_len = 0;
static size_t g_uart_rx_pos = 0;
static char   g_uart_tx_log[8192];
static size_t g_uart_tx_len = 0;

static void uart_inject_rx(const char *s) {
    size_t n = strlen(s);
    g_uart_rx_pos = 0;
    g_uart_rx_len = n < sizeof g_uart_rx_buf ? n : sizeof g_uart_rx_buf;
    memcpy(g_uart_rx_buf, s, g_uart_rx_len);
    if (g_uart_irq_fn) { g_uart_irq_fn(); }
}

uint32_t uart_init(uart_inst_t *u, uint32_t baud) { (void)u; return baud; }
void uart_set_fifo_enabled(uart_inst_t *u, bool en) { (void)u; (void)en; }
void uart_set_irq_enables(uart_inst_t *u, bool rx, bool tx) { (void)u; (void)rx; (void)tx; }
bool uart_is_readable(uart_inst_t *u) { (void)u; return g_uart_rx_pos < g_uart_rx_len; }
char uart_getc(uart_inst_t *u) { (void)u; return g_uart_rx_buf[g_uart_rx_pos++]; }
bool uart_is_writable(uart_inst_t *u) { (void)u; return g_uart_writable; }
void uart_putc_raw(uart_inst_t *u, char c) {
    (void)u;
    if (g_uart_tx_len + 1 < sizeof g_uart_tx_log) {
        g_uart_tx_log[g_uart_tx_len++] = c;
        g_uart_tx_log[g_uart_tx_len] = '\0';
    }
}

/* ---- API & peer_fwd stubs ---- */
static int g_peer_gone_calls = 0;
static int g_api_calls = 0;
static void *g_last_ctx = NULL;

void api_handle_text(const char *line, api_reply_fn reply, void *ctx) {
    (void)line;
    g_api_calls++;
    g_last_ctx = ctx;
    if (reply) { reply("{\"ok\":true}", ctx); }
}
bool peer_fwd_handle_cb(const char *line, api_reply_fn reply, void *ctx) {
    (void)line; (void)reply; (void)ctx;
    return false;
}
void peer_fwd_client_gone_cb(api_reply_fn reply, void *ctx) {
    (void)reply; (void)ctx;
    g_peer_gone_calls++;
}

int main(void) {
    serial_link_init();
    CHECK(serial_ws_any_sub_mask() == 0, "idle on boot before any RPC RX");

    /* 1. USB CDC-ACM: default-deny (0x0000) until subscribed; TX stall (>3 s) with DTR stuck high deactivates CDC */
    g_cdc_ready = true;
    g_cdc_conn = true;
    g_cdc_tx_avail = 1024;
    g_cdc_tx_len = 0;
    cdc_inject_rx("{\"id\":1,\"op\":\"sys.ping\"}\n");
    serial_link_poll();
    void *cdc_ctx = g_last_ctx;
    CHECK(g_api_calls == 1, "CDC RPC dispatched");
    CHECK(serial_ws_any_sub_mask() == 0, "Pipe Protocol v2: CDC starts at strict 0x0000 default-deny");
    CHECK(strstr(g_cdc_tx_log, "{\"ok\":true}\n") != NULL, "CDC RPC reply written");

    /* Unsubscribed CDC blocks Class 3 events */
    g_cdc_tx_len = 0;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"tel.sample\",\"n\":0}");
    CHECK(g_cdc_tx_len == 0, "unsubscribed CDC drops Class 3 event");

    /* Class 2 originating-pipe reply passes even with 0x0000 subscription; stale epoch rejected */
    pipe_ref_t cdc_ref = serial_ws_pipe_ref(cdc_ctx);
    CHECK(pipe_ref_valid(cdc_ref), "CDC pipe_ref valid while active");
    CHECK(serial_ws_send_to_pipe(cdc_ref, "{\"evt\":\"net.ping\",\"rid\":1,\"data\":{}}"),
          "Class 2 send_to_pipe reaches unsubscribed CDC");
    CHECK(strstr(g_cdc_tx_log, "\"net.ping\"") != NULL, "Class 2 reply written to CDC");
    pipe_ref_t stale_ref = cdc_ref;
    stale_ref.epoch ^= 1u;
    CHECK(!serial_ws_send_to_pipe(stale_ref, "{\"evt\":\"net.ping\",\"rid\":1,\"data\":{}}"),
          "stale epoch rejected by send_to_pipe");

    /* Explicitly subscribe CDC to TOPIC_BIT_TEL */
    CHECK(serial_ws_set_sub_mask(cdc_ctx, TOPIC_BIT_TEL), "CDC set_sub_mask succeeds");
    CHECK((serial_ws_any_sub_mask() & TOPIC_BIT_TEL) != 0, "CDC subscribed to tel");

    /* Host stops draining USB IN buffer, but DTR stays asserted! */
    g_cdc_tx_avail = 0;
    g_cdc_tx_len = 0;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"tel\",\"n\":1}");
    g_ser_now_ms += 2500;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"tel\",\"n\":2}");
    CHECK(serial_ws_any_sub_mask() != 0, "CDC stays active during brief <3 s backpressure");

    int gone_before = g_peer_gone_calls;
    g_ser_now_ms += 600; /* total 3100 ms blocked */
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"tel\",\"n\":3}");
    CHECK(serial_ws_any_sub_mask() == 0, "CDC deactivated after >3 s TX stall even with DTR stuck high");
    CHECK(g_peer_gone_calls == gone_before + 1, "CDC deactivation notifies peer_fwd_client_gone_cb");

    /* 2. USB CDC-ACM: RX revival + 45 s RX inactivity timeout (no DTR drop) */
    g_cdc_tx_avail = 1024;
    g_cdc_tx_len = 0;
    cdc_inject_rx("{\"id\":2,\"op\":\"sys.ping\"}\n");
    serial_link_poll();
    CHECK(serial_ws_any_sub_mask() == 0, "revived CDC resets firewall to 0x0000 default-deny");
    serial_ws_set_sub_mask(cdc_ctx, TOPIC_BIT_TEL);
    CHECK(serial_ws_any_sub_mask() != 0, "revived CDC active after sys.sub");

    g_ser_now_ms += 44000;
    serial_link_poll();
    CHECK(serial_ws_any_sub_mask() != 0, "CDC still active at 44 s RX idle");
    g_ser_now_ms += 1001;
    serial_link_poll();
    CHECK(serial_ws_any_sub_mask() == 0, "CDC deactivated at 45 s RX idle even with DTR stuck high");

    /* 3. Hardware UART: unplugged cable (no flow control, TX still writable) */
    g_uart_writable = true;
    g_uart_tx_len = 0;
    uart_inject_rx("{\"id\":3,\"op\":\"sys.ping\"}\n");
    serial_link_poll();
    void *uart_ctx = g_last_ctx;
    CHECK(serial_ws_any_sub_mask() == 0, "UART starts at strict 0x0000 default-deny");
    serial_ws_set_sub_mask(uart_ctx, TOPIC_BIT_TEL);
    CHECK(serial_ws_any_sub_mask() != 0, "UART active after RPC RX + sys.sub");
    CHECK(strstr(g_uart_tx_log, "{\"ok\":true}\n") != NULL, "UART RPC reply drained");

    g_uart_tx_len = 0;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"live\",\"v\":1}");
    CHECK(strstr(g_uart_tx_log, "{\"evt\":\"live\",\"v\":1}\n") != NULL,
          "UART receives telemetry while active");

    /* Cable unplugged: TX still clocks out into thin air, but no RX for 45 s */
    g_ser_now_ms += 45001;
    serial_link_poll();
    CHECK(serial_ws_any_sub_mask() == 0, "unplugged UART deactivated after 45 s RX idle");
    g_uart_tx_len = 0;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"should_drop\"}");
    CHECK(g_uart_tx_len == 0, "no telemetry emitted to inactive UART");

    /* 4. Hardware UART: stuck CTS / full TX FIFO never blocks core0 and deactivates >3 s */
    uart_inject_rx("{\"id\":4,\"op\":\"sys.ping\"}\n");
    serial_link_poll();
    serial_ws_set_sub_mask(uart_ctx, TOPIC_BIT_TEL);
    CHECK(serial_ws_any_sub_mask() != 0, "fresh UART RX revives pipe");

    g_uart_writable = false;
    g_uart_tx_len = 0;
    uint32_t t0 = g_ser_now_ms;
    char big[200];
    memset(big, 'A', sizeof big - 1);
    big[0] = '{';
    big[sizeof big - 2] = '}';
    big[sizeof big - 1] = '\0';
    for (int i = 0; i < 20; i++) {
        serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, big);
    }
    CHECK(g_ser_now_ms == t0, "20 emits into CTS-stalled UART take 0 ms (strictly non-blocking)");
    CHECK(g_uart_tx_len == 0, "no bytes written while hardware FIFO unwritable");

    g_ser_now_ms += 3100;
    serial_link_poll();
    CHECK(serial_ws_any_sub_mask() == 0, "CTS-stalled UART deactivated after >3 s");

    /* 5. Cross-port isolation: CDC dies while UART stays healthy & streaming */
    g_uart_writable = true;
    g_cdc_tx_avail = 1024;
    cdc_inject_rx("{\"id\":5,\"op\":\"sys.ping\"}\n");
    uart_inject_rx("{\"id\":6,\"op\":\"sys.ping\"}\n");
    serial_link_poll();
    serial_ws_set_sub_mask(cdc_ctx, TOPIC_BIT_TEL);
    serial_ws_set_sub_mask(uart_ctx, TOPIC_BIT_TEL);
    CHECK(serial_ws_any_sub_mask() != 0, "both CDC and UART active");

    /* Wedge CDC TX while keeping UART healthy */
    g_cdc_tx_avail = 0;
    g_uart_tx_len = 0;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"m\",\"n\":1}");
    g_ser_now_ms += 3100;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"m\",\"n\":2}");
    CHECK(serial_ws_any_sub_mask() != 0, "healthy UART keeps sub mask non-zero after CDC dies");
    g_uart_tx_len = 0;
    serial_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"m\",\"n\":3}");
    CHECK(strstr(g_uart_tx_log, "{\"evt\":\"m\",\"n\":3}\n") != NULL,
          "healthy UART keeps streaming seamlessly after CDC stall");

    printf("serial_link_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
