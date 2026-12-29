/*
 * Multiplexed serial transport: USB CDC-ACM (CDC0) and optional hardware UART.
 *
 * Each byte stream carries two line-delimited protocols concurrently:
 *   - MCUmgr SMP serial framing (0x06 0x09 / 0x04 0x14 + base64 + '\n')
 *   - BTGW JSON-RPC ('{' ... '\n'), identical to the WebSocket API
 *
 * An optional second USB CDC-ACM interface (CDC1, CONFIG_USB_CDC_CONSOLE)
 * registers a non-blocking pico_stdio driver mirroring printf output whenever
 * a host terminal asserts DTR.
 */
#include "net/serial_link.h"

#if CONFIG_SERIAL_USB_CDC || CONFIG_SERIAL_UART

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "api/api.h"
#include "api/topic_mask.h"
#include "net/peer_fwd.h"
#include "net/pipe_health.h"
#include "pico/time.h"

#if CONFIG_OTA || CONFIG_OTA_RP2040
#include "ota/smp.h"
#include "ota/smp_serial.h"
#endif

#if CONFIG_SERIAL_USB_CDC
#include "tusb.h"
#if CONFIG_USB_CDC_CONSOLE
#include "pico/stdio.h"
#include "pico/stdio/driver.h"
#endif
#endif

#if CONFIG_SERIAL_UART
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/uart.h"
#if CONFIG_IO_PINS
#include "io/pins.h"
#endif
#endif

#define SERIAL_LINE_MAX 1600u

enum {
    PORT_KIND_CDC  = 1,
    PORT_KIND_UART = 2,
};

typedef enum {
    SERIAL_MODE_NONE = 0,
    SERIAL_MODE_JSON = 1,
    SERIAL_MODE_SMP  = 2,
} serial_mode_t;

typedef struct {
    uint8_t       kind;
    uint8_t       line[SERIAL_LINE_MAX];
    size_t        line_len;
    bool          line_overflow;
    serial_mode_t mode;
    bool          was_connected;
    uint32_t      epoch;
    pipe_sub_t    sub;
    pipe_health_t health;
#if CONFIG_OTA || CONFIG_OTA_RP2040
    smp_serial_rx_t smp_rx;
    bool          smp_inflight;
#endif
} serial_port_t;

static uint32_t serial_now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

#if CONFIG_SERIAL_USB_CDC
static serial_port_t s_cdc_port;

static int cdc0_write_all(const uint8_t *data, size_t len, bool flush) {
    if (!tud_cdc_n_ready(0)) {
        return -1;
    }
    size_t off = 0;
    absolute_time_t deadline = make_timeout_time_ms(15);
    while (off < len) {
        if (!tud_cdc_n_ready(0)) {
            return -1;
        }
        uint32_t avail = tud_cdc_n_write_available(0);
        if (avail > 0) {
            uint32_t chunk = (uint32_t)(len - off);
            if (chunk > avail) {
                chunk = avail;
            }
            uint32_t w = tud_cdc_n_write(0, data + off, chunk);
            off += w;
            if (off < len || flush) {
                tud_cdc_n_write_flush(0);
            }
            pipe_health_on_tx_ok(&s_cdc_port.health, serial_now_ms());
            deadline = make_timeout_time_ms(15);
        } else {
            tud_cdc_n_write_flush(0);
            tud_task();
            if (time_reached(deadline)) {
                (void)pipe_health_on_tx_blocked(&s_cdc_port.health, serial_now_ms(), PIPE_TX_STALL_MS);
                return -1;
            }
        }
    }
    if (flush) {
        tud_cdc_n_write_flush(0);
    }
    return 0;
}

#if CONFIG_USB_CDC_CONSOLE
static void cdc1_out_chars(const char *buf, int len) {
    if (!buf || len <= 0 || !tud_cdc_n_connected(1)) {
        return;
    }
    uint32_t avail = tud_cdc_n_write_available(1);
    if (avail == 0) {
        return;
    }
    uint32_t n = (uint32_t)len;
    if (n > avail) {
        n = avail;
    }
    tud_cdc_n_write(1, buf, n);
    tud_cdc_n_write_flush(1);
}

static void cdc1_out_flush(void) {
    if (tud_cdc_n_connected(1)) {
        tud_cdc_n_write_flush(1);
    }
}

static stdio_driver_t s_cdc1_stdio = {
    .out_chars = cdc1_out_chars,
    .out_flush = cdc1_out_flush,
#if PICO_STDIO_ENABLE_CRLF_SUPPORT
    .crlf_enabled = PICO_STDIO_DEFAULT_CRLF,
#endif
};
#endif /* CONFIG_USB_CDC_CONSOLE */
#endif /* CONFIG_SERIAL_USB_CDC */

#if CONFIG_SERIAL_UART
#if CONFIG_SERIAL_UART_ID == 0
#define SERIAL_UART_INST uart0
#define SERIAL_UART_IRQ  UART0_IRQ
#else
#define SERIAL_UART_INST uart1
#define SERIAL_UART_IRQ  UART1_IRQ
#endif

#define UART_RX_RING_SZ   2048u
#define UART_RX_RING_MASK (UART_RX_RING_SZ - 1u)
#define UART_TX_RING_SZ   2048u
#define UART_TX_RING_MASK (UART_TX_RING_SZ - 1u)

static serial_port_t    s_uart_port;
static bool             s_uart_ok;
static uint8_t          s_uart_rx[UART_RX_RING_SZ];
static volatile uint16_t s_uart_rx_head;
static volatile uint16_t s_uart_rx_tail;
static uint8_t          s_uart_tx[UART_TX_RING_SZ];
static uint16_t         s_uart_tx_head;
static uint16_t         s_uart_tx_tail;

static void on_uart_rx_irq(void) {
    while (uart_is_readable(SERIAL_UART_INST)) {
        uint8_t ch = (uint8_t)uart_getc(SERIAL_UART_INST);
        uint16_t next = (uint16_t)((s_uart_rx_head + 1u) & UART_RX_RING_MASK);
        if (next != s_uart_rx_tail) {
            s_uart_rx[s_uart_rx_head] = ch;
            s_uart_rx_head = next;
        }
    }
}

static uint16_t uart_tx_free(void) {
    uint16_t used = (uint16_t)((s_uart_tx_head - s_uart_tx_tail) & UART_TX_RING_MASK);
    return (uint16_t)((UART_TX_RING_SZ - 1u) - used);
}

static void uart_tx_drain(uint32_t now_ms) {
    if (!s_uart_ok) { return; }
    bool sent = false;
    while (s_uart_tx_tail != s_uart_tx_head && uart_is_writable(SERIAL_UART_INST)) {
        uart_putc_raw(SERIAL_UART_INST, (char)s_uart_tx[s_uart_tx_tail]);
        s_uart_tx_tail = (uint16_t)((s_uart_tx_tail + 1u) & UART_TX_RING_MASK);
        sent = true;
    }
    if (sent) {
        pipe_health_on_tx_ok(&s_uart_port.health, now_ms);
    } else if (s_uart_tx_tail != s_uart_tx_head) {
        /* Hardware TX FIFO stuck full (e.g. CTS held high) */
        (void)pipe_health_on_tx_blocked(&s_uart_port.health, now_ms, PIPE_TX_STALL_MS);
    }
}

static int uart_tx_enqueue_nonblock(const uint8_t *data, size_t len, bool add_nl) {
    if (!s_uart_ok) { return -1; }
    size_t need = len + (add_nl ? 1u : 0u);
    uint32_t now = serial_now_ms();
    uart_tx_drain(now);
    if (need > (size_t)uart_tx_free()) {
        (void)pipe_health_on_tx_blocked(&s_uart_port.health, now, PIPE_TX_STALL_MS);
        return -1;
    }
    for (size_t i = 0; i < len; i++) {
        s_uart_tx[s_uart_tx_head] = data[i];
        s_uart_tx_head = (uint16_t)((s_uart_tx_head + 1u) & UART_TX_RING_MASK);
    }
    if (add_nl) {
        s_uart_tx[s_uart_tx_head] = '\n';
        s_uart_tx_head = (uint16_t)((s_uart_tx_head + 1u) & UART_TX_RING_MASK);
    }
    uart_tx_drain(now);
    return 0;
}

static int uart_write_all(const uint8_t *data, size_t len) {
    if (!s_uart_ok) {
        return -1;
    }
    /* Non-blocking enqueue into UART TX ring (with bounded 15 ms drain wait for
     * RPC/SMP replies) so a disconnected/CTS-stalled UART can NEVER deadlock core0. */
    size_t off = 0;
    absolute_time_t deadline = make_timeout_time_ms(15);
    while (off < len) {
        uart_tx_drain(serial_now_ms());
        uint16_t room = uart_tx_free();
        if (room > 0u) {
            size_t chunk = len - off;
            if (chunk > room) { chunk = room; }
            for (size_t i = 0; i < chunk; i++) {
                s_uart_tx[s_uart_tx_head] = data[off + i];
                s_uart_tx_head = (uint16_t)((s_uart_tx_head + 1u) & UART_TX_RING_MASK);
            }
            off += chunk;
            uart_tx_drain(serial_now_ms());
            deadline = make_timeout_time_ms(15);
        } else if (time_reached(deadline)) {
            (void)pipe_health_on_tx_blocked(&s_uart_port.health, serial_now_ms(), PIPE_TX_STALL_MS);
            return -1;
        }
    }
    return 0;
}
#endif /* CONFIG_SERIAL_UART */

static int port_write(serial_port_t *p, const uint8_t *data, size_t len, bool flush) {
    if (!p || !data || len == 0) {
        return 0;
    }
#if CONFIG_SERIAL_USB_CDC
    if (p->kind == PORT_KIND_CDC) {
        return cdc0_write_all(data, len, flush);
    }
#endif
#if CONFIG_SERIAL_UART
    if (p->kind == PORT_KIND_UART) {
        (void)flush;
        return uart_write_all(data, len);
    }
#endif
    return -1;
}

static void serial_reply_cb(const char *line, void *ctx);

static void port_reset_session(serial_port_t *p) {
    if (p->mode == SERIAL_MODE_JSON) {
        peer_fwd_client_gone_cb(serial_reply_cb, p);
    }
    p->line_len = 0;
    p->line_overflow = false;
    p->mode = SERIAL_MODE_NONE;
    p->epoch++;
    if (p->epoch == 0u) { p->epoch = 1u; }
    pipe_sub_reset(&p->sub);
    pipe_health_reset(&p->health);
#if CONFIG_SERIAL_UART
    if (p->kind == PORT_KIND_UART) {
        s_uart_tx_head = 0;
        s_uart_tx_tail = 0;
    }
#endif
#if CONFIG_OTA || CONFIG_OTA_RP2040
    smp_serial_rx_reset(&p->smp_rx);
    p->smp_inflight = false;
#endif
}

static void serial_reply_cb(const char *line, void *ctx) {
    serial_port_t *p = (serial_port_t *)ctx;
    if (!p || !line || p->mode != SERIAL_MODE_JSON) {
        return;
    }
    size_t n = strlen(line);
    if (n == 0) {
        return;
    }
    const uint8_t nl = '\n';
    if (port_write(p, (const uint8_t *)line, n, false) == 0) {
        (void)port_write(p, &nl, 1, true);
    }
}

#if CONFIG_OTA || CONFIG_OTA_RP2040
static int serial_smp_write_cb(void *ctx, const uint8_t *data, size_t len) {
    serial_port_t *p = (serial_port_t *)ctx;
    return port_write(p, data, len, true);
}

static void serial_smp_done(void *ctx, const uint8_t *rsp, size_t rsp_len) {
    serial_port_t *p = (serial_port_t *)ctx;
    if (!p || !p->smp_inflight) {
        return;
    }
    p->smp_inflight = false;
    if (rsp && rsp_len > 0) {
        (void)smp_serial_encode(rsp, rsp_len, serial_smp_write_cb, p);
    }
}
#endif

static void dispatch_json_line(serial_port_t *p, uint8_t *line, size_t len) {
    line[len] = '\0';
    p->mode = SERIAL_MODE_JSON;
    pipe_health_on_rx(&p->health, serial_now_ms());
    if (peer_fwd_handle_cb((const char *)line, serial_reply_cb, p)) {
        return;
    }
    api_handle_text((const char *)line, serial_reply_cb, p);
}

static void process_line(serial_port_t *p, uint8_t *line, size_t len) {
    if (len == 0) {
        return;
    }
#if CONFIG_OTA || CONFIG_OTA_RP2040
    smp_serial_line_kind_t kind = smp_serial_classify(line, len);
    if (kind == SMP_SERIAL_LINE_SMP_START || kind == SMP_SERIAL_LINE_SMP_CONT) {
        p->mode = SERIAL_MODE_SMP;
        const uint8_t *frame = NULL;
        size_t flen = 0;
        smp_serial_rx_res_t r = smp_serial_rx_feed(&p->smp_rx, line, len, &frame, &flen);
        if (r == SMP_SERIAL_RX_DONE && frame && flen > 0) {
            if (!p->smp_inflight) {
                p->smp_inflight = true;
                if (!smp_submit(frame, flen, serial_smp_done, p)) {
                    p->smp_inflight = false;
                }
            }
        }
        return;
    }
    if (kind == SMP_SERIAL_LINE_JSON) {
        dispatch_json_line(p, line, len);
    }
#else
    size_t i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) {
        i++;
    }
    if (i < len && line[i] == '{') {
        dispatch_json_line(p, line + i, len - i);
    }
#endif
}

static void port_feed_byte(serial_port_t *p, uint8_t ch) {
    if (ch == '\r') {
        return;
    }
    if (ch == '\n') {
        if (p->line_overflow) {
            p->line_len = 0;
            p->line_overflow = false;
            return;
        }
        size_t len = p->line_len;
        p->line_len = 0;
        if (len > 0) {
            process_line(p, p->line, len);
        }
        return;
    }
    if (p->line_overflow) {
        return;
    }
    if (p->line_len + 1u < sizeof(p->line)) {
        p->line[p->line_len++] = ch;
    } else {
        p->line_overflow = true;
    }
}

static void serial_emit_to_port_nonblock(serial_port_t *p, const char *line, size_t len, uint32_t now) {
#if CONFIG_SERIAL_USB_CDC
    if (p->kind == PORT_KIND_CDC) {
        if (!tud_cdc_n_ready(0)) { return; }
        if (tud_cdc_n_write_available(0) >= len + 1u) {
            tud_cdc_n_write(0, line, (uint32_t)len);
            tud_cdc_n_write_char(0, '\n');
            tud_cdc_n_write_flush(0);
            pipe_health_on_tx_ok(&p->health, now);
        } else if (pipe_health_on_tx_blocked(&p->health, now, PIPE_TX_STALL_MS)) {
            port_reset_session(p);
        }
        return;
    }
#endif
#if CONFIG_SERIAL_UART
    if (p->kind == PORT_KIND_UART && s_uart_ok) {
        if (uart_tx_enqueue_nonblock((const uint8_t *)line, len, true) != 0 &&
            !pipe_health_is_active(&p->health)) {
            port_reset_session(p);
        }
    }
#endif
}

void serial_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line) {
    if (!core_bit || !line || !line[0]) { return; }
    size_t len = strlen(line);
    uint32_t now = serial_now_ms();
#if CONFIG_SERIAL_USB_CDC
    if (s_cdc_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_cdc_port.health) &&
        tud_cdc_n_ready(0) &&
        pipe_sub_allows_core(&s_cdc_port.sub, core_bit, rate, now)) {
        serial_emit_to_port_nonblock(&s_cdc_port, line, len, now);
    }
#endif
#if CONFIG_SERIAL_UART
    if (s_uart_ok && s_uart_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_uart_port.health) &&
        pipe_sub_allows_core(&s_uart_port.sub, core_bit, rate, now)) {
        serial_emit_to_port_nonblock(&s_uart_port, line, len, now);
    }
#endif
}

void serial_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line) {
    if (mod_slot < 0 || !line || !line[0]) { return; }
    size_t len = strlen(line);
    uint32_t now = serial_now_ms();
#if CONFIG_SERIAL_USB_CDC
    if (s_cdc_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_cdc_port.health) &&
        tud_cdc_n_ready(0) &&
        pipe_sub_allows_pex(&s_cdc_port.sub, mod_slot, ev_id, rate, now)) {
        serial_emit_to_port_nonblock(&s_cdc_port, line, len, now);
    }
#endif
#if CONFIG_SERIAL_UART
    if (s_uart_ok && s_uart_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_uart_port.health) &&
        pipe_sub_allows_pex(&s_uart_port.sub, mod_slot, ev_id, rate, now)) {
        serial_emit_to_port_nonblock(&s_uart_port, line, len, now);
    }
#endif
}

void serial_ws_emit_masked(uint16_t topic_bit, const char *line) {
    serial_ws_emit_core(topic_bit, PIPE_RATE_STATE, line);
}

uint16_t serial_ws_any_sub_mask(void) {
    uint16_t m = 0;
#if CONFIG_SERIAL_USB_CDC
    if (s_cdc_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_cdc_port.health) &&
        tud_cdc_n_ready(0)) {
        m |= s_cdc_port.sub.core_mask;
    }
#endif
#if CONFIG_SERIAL_UART
    if (s_uart_ok && s_uart_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_uart_port.health)) {
        m |= s_uart_port.sub.core_mask;
    }
#endif
    return m;
}

bool serial_ws_any_wants_pex(int mod_slot, int ev_id) {
#if CONFIG_SERIAL_USB_CDC
    if (s_cdc_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_cdc_port.health) &&
        tud_cdc_n_ready(0) &&
        pipe_sub_wants_pex(&s_cdc_port.sub, mod_slot, ev_id)) {
        return true;
    }
#endif
#if CONFIG_SERIAL_UART
    if (s_uart_ok && s_uart_port.mode == SERIAL_MODE_JSON &&
        pipe_health_is_active(&s_uart_port.health) &&
        pipe_sub_wants_pex(&s_uart_port.sub, mod_slot, ev_id)) {
        return true;
    }
#endif
    return false;
}

void serial_ws_rebind_all_subs(void) {
#if CONFIG_SERIAL_USB_CDC
    pipe_sub_rebind(&s_cdc_port.sub);
#endif
#if CONFIG_SERIAL_UART
    pipe_sub_rebind(&s_uart_port.sub);
#endif
}

static serial_port_t *serial_port_from_ctx(void *ctx) {
    if (!ctx) { return NULL; }
#if CONFIG_SERIAL_USB_CDC
    if (ctx == &s_cdc_port) { return &s_cdc_port; }
#endif
#if CONFIG_SERIAL_UART
    if (ctx == &s_uart_port) { return &s_uart_port; }
#endif
    return NULL;
}

pipe_sub_t *serial_ws_pipe_sub(void *ctx) {
    serial_port_t *p = serial_port_from_ctx(ctx);
    return p ? &p->sub : NULL;
}

pipe_ref_t serial_ws_pipe_ref(void *ctx) {
    pipe_ref_t r = {0, 0, 0, 0};
    serial_port_t *p = serial_port_from_ctx(ctx);
    if (!p || p->mode != SERIAL_MODE_JSON) { return r; }
    r.kind   = PIPE_KIND_SERIAL;
    r.slot   = (p->kind == PORT_KIND_UART) ? 1u : 0u;
    r.handle = r.slot;
    r.epoch  = p->epoch;
    return r;
}

bool serial_ws_send_to_pipe(pipe_ref_t ref, const char *line) {
    if (ref.kind != PIPE_KIND_SERIAL || !line || !line[0]) { return false; }
    serial_port_t *p = NULL;
#if CONFIG_SERIAL_USB_CDC
    if (ref.slot == 0u) { p = &s_cdc_port; }
#endif
#if CONFIG_SERIAL_UART
    if (ref.slot == 1u && s_uart_ok) { p = &s_uart_port; }
#endif
    if (!p || p->mode != SERIAL_MODE_JSON || p->epoch != ref.epoch ||
        !pipe_health_is_active(&p->health)) {
        return false;
    }
    serial_reply_cb(line, p);
    return true;
}

bool serial_ws_get_sub_mask(void *ctx, uint16_t *out) {
    serial_port_t *p = serial_port_from_ctx(ctx);
    if (!p || !out) { return false; }
    *out = p->sub.core_mask;
    return true;
}

bool serial_ws_set_sub_mask(void *ctx, uint16_t mask) {
    serial_port_t *p = serial_port_from_ctx(ctx);
    if (!p) { return false; }
    p->sub.core_mask = (uint16_t)(mask & TOPIC_MASK_ALL);
    return true;
}

void serial_link_init(void) {
#if CONFIG_SERIAL_USB_CDC
    s_cdc_port.kind = PORT_KIND_CDC;
    port_reset_session(&s_cdc_port);
    s_cdc_port.was_connected = false;
#if CONFIG_USB_CDC_CONSOLE
    stdio_set_driver_enabled(&s_cdc1_stdio, true);
    printf("serial: usb cdc0 (protocol) + cdc1 (console mirror) ready\n");
#else
    printf("serial: usb cdc0 (protocol) ready\n");
#endif
#endif

#if CONFIG_SERIAL_UART
    s_uart_port.kind = PORT_KIND_UART;
    port_reset_session(&s_uart_port);
    s_uart_rx_head = 0;
    s_uart_rx_tail = 0;
#if CONFIG_IO_PINS
    {
        const char *err = NULL;
        pins_init();
        if (!pins_claim(CONFIG_SERIAL_UART_TX_GPIO, PIN_FN_UART, PIN_OWNER_SYSTEM, "serial_uart", &err)) {
            printf("serial: uart TX GPIO %d claim failed (%s)\n",
                   CONFIG_SERIAL_UART_TX_GPIO, err ? err : "?");
            s_uart_ok = false;
        } else if (!pins_claim(CONFIG_SERIAL_UART_RX_GPIO, PIN_FN_UART, PIN_OWNER_SYSTEM, "serial_uart", &err)) {
            printf("serial: uart RX GPIO %d claim failed (%s)\n",
                   CONFIG_SERIAL_UART_RX_GPIO, err ? err : "?");
            s_uart_ok = false;
        } else {
            s_uart_ok = true;
        }
    }
#else
    s_uart_ok = true;
#endif
    if (s_uart_ok) {
        uart_init(SERIAL_UART_INST, CONFIG_SERIAL_UART_BAUD);
        gpio_set_function(CONFIG_SERIAL_UART_TX_GPIO, GPIO_FUNC_UART);
        gpio_set_function(CONFIG_SERIAL_UART_RX_GPIO, GPIO_FUNC_UART);
        uart_set_fifo_enabled(SERIAL_UART_INST, true);
        irq_set_exclusive_handler(SERIAL_UART_IRQ, on_uart_rx_irq);
        irq_set_enabled(SERIAL_UART_IRQ, true);
        uart_set_irq_enables(SERIAL_UART_INST, true, false);
        printf("serial: uart%d up (tx=%d rx=%d baud=%d)\n",
               CONFIG_SERIAL_UART_ID, CONFIG_SERIAL_UART_TX_GPIO,
               CONFIG_SERIAL_UART_RX_GPIO, CONFIG_SERIAL_UART_BAUD);
    }
#endif
}

void serial_link_poll(void) {
    uint32_t now = serial_now_ms();
#if CONFIG_SERIAL_USB_CDC
    {
        serial_port_t *p = &s_cdc_port;
        bool ready = tud_cdc_n_ready(0);
        bool conn = tud_cdc_n_connected(0);
        if (!ready || (p->was_connected && !conn)) {
            port_reset_session(p);
        }
        p->was_connected = conn;
        if (ready) {
            uint8_t tmp[64];
            size_t budget = 1024;
            while (budget > 0 && tud_cdc_n_available(0) > 0) {
#if CONFIG_OTA || CONFIG_OTA_RP2040
                if (p->smp_inflight) {
                    break;
                }
#endif
                uint32_t want = budget < sizeof tmp ? (uint32_t)budget : (uint32_t)sizeof tmp;
                uint32_t n = tud_cdc_n_read(0, tmp, want);
                if (n == 0) {
                    break;
                }
                if (p->mode == SERIAL_MODE_JSON) {
                    pipe_health_on_rx(&p->health, now);
                }
                budget -= n;
                for (uint32_t i = 0; i < n; i++) {
                    port_feed_byte(p, tmp[i]);
                }
            }
            if (p->mode == SERIAL_MODE_JSON &&
                pipe_health_poll(&p->health, now, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS)) {
                port_reset_session(p);
            }
        }
    }
#endif

#if CONFIG_SERIAL_UART
    if (s_uart_ok) {
        serial_port_t *p = &s_uart_port;
        uart_tx_drain(now);
        size_t budget = 1024;
        while (budget > 0 && s_uart_rx_tail != s_uart_rx_head) {
#if CONFIG_OTA || CONFIG_OTA_RP2040
            if (p->smp_inflight) {
                break;
            }
#endif
            uint8_t ch = s_uart_rx[s_uart_rx_tail];
            s_uart_rx_tail = (uint16_t)((s_uart_rx_tail + 1u) & UART_RX_RING_MASK);
            if (p->mode == SERIAL_MODE_JSON) {
                pipe_health_on_rx(&p->health, now);
            }
            budget--;
            port_feed_byte(p, ch);
        }
        uart_tx_drain(now);
        if (p->mode == SERIAL_MODE_JSON &&
            pipe_health_poll(&p->health, now, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS)) {
            port_reset_session(p);
        }
    }
#endif
}

#endif /* CONFIG_SERIAL_USB_CDC || CONFIG_SERIAL_UART */
