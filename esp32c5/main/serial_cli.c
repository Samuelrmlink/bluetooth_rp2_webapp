#include "serial_cli.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "driver/usb_serial_jtag.h"
#include "soc/usb_serial_jtag_reg.h"
#include "soc/usb_serial_jtag_struct.h"
#if CONFIG_BTGW_SERIAL_UART
#include "driver/uart.h"
#endif
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "api/topic_mask.h"
#include "cfg_wifi.h"
#include "http_api.h"
#include "net/pipe_health.h"
#include "ota/smp_serial.h"
#include "peer_fwd.h"
#include "smp_udp.h"
#include "wifi_sta.h"

#define LINE_BUF_SZ 4096u
#define USB_RX_BUF  1536
#define USB_TX_BUF  1024

typedef enum {
    SERIAL_MODE_CLI = 0,
    SERIAL_MODE_RPC = 1,
    SERIAL_MODE_SMP = 2,
} serial_mode_t;

typedef struct {
    bool ready;
    bool is_uart;
    bool drop;
    serial_mode_t mode;
    char *line;
    size_t len;
    smp_serial_rx_t *smp_rx;
    pipe_health_t health;
} serial_port_t;

static uint32_t ser_now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static void port_deactivate_rpc(serial_port_t *p) {
    if (!p) return;
    int port_id = p->is_uart ? 1 : 0;
    if (p->mode == SERIAL_MODE_RPC) {
        http_api_serial_closed(port_id);
    }
    p->mode = SERIAL_MODE_CLI;
    p->len = 0;
    p->drop = false;
    pipe_health_reset(&p->health);
    if (p->smp_rx) smp_serial_rx_reset(p->smp_rx);
}

static serial_port_t s_usb;
#if CONFIG_BTGW_SERIAL_UART
static serial_port_t s_uart;
#endif
static SemaphoreHandle_t s_tx_mu;
static vprintf_like_t s_orig_vprintf;
static int64_t s_last_act_us;
static char s_log_raw[160];
static char s_log_js[240];

static void *ser_alloc(size_t n) {
#if CONFIG_BTGW_BUFS_IN_PSRAM
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static int port_write_locked(const serial_port_t *p, const uint8_t *data, size_t len, uint32_t timeout_ms) {
    if (!p || !data || !len) return -1;
#if CONFIG_BTGW_SERIAL_UART
    if (p->is_uart) {
        return uart_write_bytes(CONFIG_BTGW_SERIAL_UART_PORT, data, len) == (int)len ? 0 : -1;
    }
#endif
    if (!usb_serial_jtag_is_connected()) return -1;
    if (timeout_ms == 0) {
        return usb_serial_jtag_write_bytes(data, len, 0) == (int)len ? 0 : -1;
    }
    TickType_t ticks = pdMS_TO_TICKS(timeout_ms);
    if (ticks == 0) ticks = 1;
    size_t off = 0;
    while (off < len) {
        if (!usb_serial_jtag_is_connected()) return -1;
        int w = usb_serial_jtag_write_bytes(data + off, len - off, ticks);
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static void port_write_tx(const serial_port_t *p, const uint8_t *data, size_t len, uint32_t timeout_ms) {
    if (!s_tx_mu) return;
    TickType_t w = timeout_ms ? (pdMS_TO_TICKS(timeout_ms) ? pdMS_TO_TICKS(timeout_ms) : 1) : 0;
    if (xSemaphoreTake(s_tx_mu, w) != pdTRUE) return;
    port_write_locked(p, data, len, timeout_ms);
    xSemaphoreGive(s_tx_mu);
}

static int smp_write_cb(void *ctx, const uint8_t *data, size_t len) {
    return port_write_locked((const serial_port_t *)ctx, data, len, 10);
}

static void cli_printf(const serial_port_t *p, const char *fmt, ...) {
    char out[224];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, sizeof out, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof out) n = (int)(sizeof out - 1);
    port_write_tx(p, (const uint8_t *)out, (size_t)n, 10);
}

static int log_vprintf(const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int r = s_orig_vprintf ? s_orig_vprintf(fmt, ap) : vprintf(fmt, ap);

    if (!s_usb.ready || s_usb.mode == SERIAL_MODE_SMP ||
        xPortInIsrContext() || !usb_serial_jtag_is_connected() || !s_tx_mu) {
        va_end(ap2);
        return r;
    }
    if (xSemaphoreTake(s_tx_mu, 0) != pdTRUE) {
        va_end(ap2);
        return r;
    }
    if (s_usb.mode != SERIAL_MODE_SMP && usb_serial_jtag_is_connected()) {
        int n = vsnprintf(s_log_raw, sizeof s_log_raw, fmt, ap2);
        if (n > 0) {
            if ((size_t)n >= sizeof s_log_raw) n = (int)(sizeof s_log_raw - 1);
            if (s_usb.mode == SERIAL_MODE_CLI) {
                usb_serial_jtag_write_bytes(s_log_raw, (size_t)n, 0);
            } else if (s_usb.mode == SERIAL_MODE_RPC && http_api_serial_wants(0, TOPIC_BIT_LOG)) {
                while (n > 0 && (s_log_raw[n - 1] == '\n' || s_log_raw[n - 1] == '\r')) n--;
                s_log_raw[n] = '\0';
                if (n > 0) {
                    static const char pfx[] = "{\"evt\":\"log\",\"data\":{\"msg\":\"";
                    size_t j = sizeof(pfx) - 1u;
                    memcpy(s_log_js, pfx, j);
                    for (const char *q = s_log_raw; *q && j + 6u < sizeof s_log_js; q++) {
                        unsigned char c = (unsigned char)*q;
                        if (c == 0x1bu && q[1] == '[') {
                            q += 2;
                            while (*q && *q != 'm') q++;
                            if (!*q) break;
                            continue;
                        }
                        if (c == '"' || c == '\\') { s_log_js[j++] = '\\'; s_log_js[j++] = (char)c; }
                        else if (c == '\t') { s_log_js[j++] = '\\'; s_log_js[j++] = 't'; }
                        else if (c >= 0x20u) s_log_js[j++] = (char)c;
                    }
                    memcpy(s_log_js + j, "\"}}\n", 4);
                    j += 4u;
                    usb_serial_jtag_write_bytes(s_log_js, j, 0);
                }
            }
        }
    }
    va_end(ap2);
    xSemaphoreGive(s_tx_mu);
    return r;
}

bool serial_cli_port_rpc_active(int port_id) {
    if (port_id == 0) {
        return s_usb.ready && s_usb.mode == SERIAL_MODE_RPC &&
               pipe_health_is_active(&s_usb.health) && usb_serial_jtag_is_connected();
    }
#if CONFIG_BTGW_SERIAL_UART
    if (port_id == 1) {
        return s_uart.ready && s_uart.mode == SERIAL_MODE_RPC &&
               pipe_health_is_active(&s_uart.health);
    }
#endif
    return false;
}

void serial_cli_emit_event_port(int port_id, const char *line, size_t len) {
    if (!line || !len || !s_tx_mu || xPortInIsrContext()) return;
    uint32_t now = ser_now_ms();
    if (port_id == 0) {
        if (!s_usb.ready || s_usb.mode != SERIAL_MODE_RPC ||
            !pipe_health_is_active(&s_usb.health) || !usb_serial_jtag_is_connected() || len >= LINE_BUF_SZ)
            return;
        if (xSemaphoreTake(s_tx_mu, 0) != pdTRUE) return;
        bool stalled = false;
        if (s_usb.ready && s_usb.mode == SERIAL_MODE_RPC &&
            pipe_health_is_active(&s_usb.health) && usb_serial_jtag_is_connected()) {
            /* Non-blocking telemetry emit: never stall s_tx_mu or other clients. */
            if (port_write_locked(&s_usb, (const uint8_t *)line, len, 0u) == 0) {
                static const uint8_t nl = '\n';
                (void)port_write_locked(&s_usb, &nl, 1, 0u);
                pipe_health_on_tx_ok(&s_usb.health, now);
            } else {
                stalled = pipe_health_on_tx_blocked(&s_usb.health, now, PIPE_TX_STALL_MS);
            }
        }
        xSemaphoreGive(s_tx_mu);
        if (stalled) port_deactivate_rpc(&s_usb);
        return;
    }
#if CONFIG_BTGW_SERIAL_UART
    if (port_id == 1) {
        if (!s_uart.ready || s_uart.mode != SERIAL_MODE_RPC ||
            !pipe_health_is_active(&s_uart.health)) return;
        if (xSemaphoreTake(s_tx_mu, 0) != pdTRUE) return;
        bool stalled = false;
        if (s_uart.ready && s_uart.mode == SERIAL_MODE_RPC &&
            pipe_health_is_active(&s_uart.health)) {
            size_t avail = 0;
            if (uart_get_tx_buffer_free_size(CONFIG_BTGW_SERIAL_UART_PORT, &avail) == ESP_OK &&
                avail >= len + 1u) {
                uart_write_bytes(CONFIG_BTGW_SERIAL_UART_PORT, line, len);
                uart_write_bytes(CONFIG_BTGW_SERIAL_UART_PORT, "\n", 1);
                pipe_health_on_tx_ok(&s_uart.health, now);
            } else {
                stalled = pipe_health_on_tx_blocked(&s_uart.health, now, PIPE_TX_STALL_MS);
            }
        }
        xSemaphoreGive(s_tx_mu);
        if (stalled) port_deactivate_rpc(&s_uart);
    }
#endif
}

void serial_cli_emit_event(const char *line, size_t len) {
    serial_cli_emit_event_port(0, line, len);
#if CONFIG_BTGW_SERIAL_UART
    serial_cli_emit_event_port(1, line, len);
#endif
}

static int split_args(char *s, char *argv[], int max_args) {
    int argc = 0;
    while (*s && argc < max_args) {
        while (*s && isspace((unsigned char)*s)) s++;
        if (!*s) break;
        char q = 0;
        if (*s == '"' || *s == '\'') {
            q = *s++;
            argv[argc++] = s;
            while (*s && *s != q) s++;
            if (*s == q) *s++ = '\0';
        } else {
            argv[argc++] = s;
            while (*s && !isspace((unsigned char)*s)) s++;
            if (*s) *s++ = '\0';
        }
    }
    return argc;
}

static void handle_cli_line(const serial_port_t *p, char *line) {
    char *argv[6];
    int argc = split_args(line, argv, 6);
    if (argc == 0) return;

    if (!strcmp(argv[0], "help") || !strcmp(argv[0], "?")) {
        cli_printf(p,
                   "wifi [status|list|add|join|forget|mode], reboot\r\n");
        return;
    }
    if (!strcmp(argv[0], "reboot")) {
        cli_printf(p, "rebooting...\r\n");
        cfg_tick();
        esp_restart();
        return;
    }
    if (!strcmp(argv[0], "wifi")) {
        if (argc == 1 || !strcmp(argv[1], "status")) {
            char ip[16] = "";
            wifi_ip(ip, sizeof ip);
            const char *ssid = wifi_current_ssid();
            cli_printf(p, "wifi: mode=%s link=%s ssid='%s' ip=%s saved=%d\r\n",
                       cfg_mode(), wifi_has_addr() ? "up" : "down",
                       (ssid && ssid[0]) ? ssid : "(none)",
                       ip[0] ? ip : "(none)", cfg_net_count());
            return;
        }
        if (!strcmp(argv[1], "list")) {
            int n = cfg_net_count();
            const char *cur = wifi_current_ssid();
            cli_printf(p, "saved (%d):\r\n", n);
            for (int i = 0; i < n; i++) {
                char ssid[CFG_SSID_MAX + 1];
                if (cfg_net_at(i, ssid, sizeof ssid, NULL, 0)) {
                    bool active = cur && cur[0] && !strcmp(cur, ssid);
                    cli_printf(p, "  [%d] %c %s\r\n", i, active ? '*' : ' ', ssid);
                }
            }
            return;
        }
        if (!strcmp(argv[1], "add") && argc >= 3) {
            if (!cfg_net_upsert(argv[2], argc >= 4 ? argv[3] : "")) {
                cli_printf(p, "error: bad ssid/psk\r\n");
                return;
            }
            cfg_tick();
            cli_printf(p, "saved '%s' (%d)\r\n", argv[2], cfg_net_count());
            return;
        }
        if (!strcmp(argv[1], "join") && argc >= 3) {
            if (!wifi_join(argv[2], argc >= 4 ? argv[3] : NULL)) {
                cli_printf(p, "error: join failed\r\n");
                return;
            }
            cfg_tick();
            cli_printf(p, "joining '%s'...\r\n", argv[2]);
            return;
        }
        if (!strcmp(argv[1], "forget") && argc >= 3) {
            bool had = cfg_net_forget(argv[2]);
            cfg_tick();
            cli_printf(p, "%s '%s'\r\n", had ? "forgot" : "not found:", argv[2]);
            return;
        }
        if (!strcmp(argv[1], "mode")) {
            if (argc >= 3) {
                if (!cfg_set_mode(argv[2])) {
                    cli_printf(p, "error: auto|sta|ap|both|off\r\n");
                    return;
                }
                cfg_tick();
                wifi_apply_cfg();
            }
            cli_printf(p, "mode=%s\r\n", cfg_mode());
            return;
        }
    }
    cli_printf(p, "unknown: '%s' (try 'help')\r\n", argv[0]);
}

static void serial_peer_reply(const char *line, void *user) {
    const serial_port_t *p = (const serial_port_t *)user;
    if (!p || !p->ready || p->mode != SERIAL_MODE_RPC || !line || !s_tx_mu || xPortInIsrContext()) return;
    size_t len = strlen(line);
    if (!len) return;
    if (xSemaphoreTake(s_tx_mu, pdMS_TO_TICKS(50)) != pdTRUE) return;
    if (p->ready && p->mode == SERIAL_MODE_RPC &&
        port_write_locked(p, (const uint8_t *)line, len, 50) == 0) {
        static const uint8_t nl = '\n';
        port_write_locked(p, &nl, 1, 50);
    }
    xSemaphoreGive(s_tx_mu);
}

static void process_line(serial_port_t *p) {
    smp_serial_line_kind_t k = smp_serial_classify((const uint8_t *)p->line, p->len);
    if (k == SMP_SERIAL_LINE_JSON) {
        int port_id = p->is_uart ? 1 : 0;
        pipe_health_on_rx(&p->health, ser_now_ms());
        if (p->mode != SERIAL_MODE_RPC) {
            p->mode = SERIAL_MODE_RPC;
            http_api_serial_open(port_id);
        }
        p->line[p->len] = '\0';
        if (peer_fwd_handle_client(p->line, PEER_CLI_SERIAL, port_id, serial_peer_reply, p)) return;
        int rn = http_api_dispatch_serial(port_id, p->line, p->line, LINE_BUF_SZ);
        if (rn > 0 && (size_t)rn < LINE_BUF_SZ) {
            p->line[rn++] = '\n';
            port_write_tx(p, (const uint8_t *)p->line, (size_t)rn, 50);
        }
        return;
    }
    if (k == SMP_SERIAL_LINE_SMP_START || k == SMP_SERIAL_LINE_SMP_CONT) {
        if (k == SMP_SERIAL_LINE_SMP_START && p->mode == SERIAL_MODE_CLI) {
            p->mode = SERIAL_MODE_SMP;
        }
        if (!p->smp_rx) return;
        const uint8_t *frame = NULL;
        size_t flen = 0;
        if (smp_serial_rx_feed(p->smp_rx, (const uint8_t *)p->line, p->len, &frame, &flen) == SMP_SERIAL_RX_DONE) {
            size_t rsp_len = 0;
            if (smp_exec_sync(frame, flen, (uint8_t *)p->line, SMP_BUF, &rsp_len, 15000) == 0 && s_tx_mu) {
                if (xSemaphoreTake(s_tx_mu, pdMS_TO_TICKS(50)) == pdTRUE) {
                    smp_serial_encode((const uint8_t *)p->line, rsp_len, smp_write_cb, p);
                    xSemaphoreGive(s_tx_mu);
                }
            }
        }
        return;
    }
    if (p->mode == SERIAL_MODE_CLI) {
        p->line[p->len] = '\0';
        cli_printf(p, "\r\n");
        handle_cli_line(p, p->line);
    }
}

static void feed_bytes(serial_port_t *p, const uint8_t *buf, int n) {
    for (int i = 0; i < n; i++) {
        uint8_t b = buf[i];
        if (p->drop) {
            if (b == '\n' || (p->mode == SERIAL_MODE_CLI && b == '\r')) {
                p->drop = false;
                p->len = 0;
            }
            continue;
        }
        bool cli_text = (p->mode == SERIAL_MODE_CLI) &&
                        (p->len == 0 || (p->line[0] != '{' && (uint8_t)p->line[0] >= 0x20u));
        if (b == '\n') {
            if (p->len > 0) {
                process_line(p);
                p->len = 0;
            }
        } else if (b == '\r') {
            if (cli_text && p->len > 0) {
                process_line(p);
                p->len = 0;
            }
        } else if (cli_text && (b == 0x08u || b == 0x7fu)) {
            if (p->len > 0) {
                p->len--;
                cli_printf(p, "\b \b");
            }
        } else if (b >= 0x20u ||
                   (p->len < 2u && (b == SMP_SERIAL_START_0 || b == SMP_SERIAL_START_1 ||
                                    b == SMP_SERIAL_CONT_0 || b == SMP_SERIAL_CONT_1))) {
            if (p->len + 2u >= LINE_BUF_SZ) {
                p->drop = true;
                p->len = 0;
                continue;
            }
            p->line[p->len++] = (char)b;
            if (p->mode == SERIAL_MODE_CLI && p->line[0] != '{' && (uint8_t)p->line[0] >= 0x20u) {
                port_write_tx(p, &b, 1, 0);
            }
        }
    }
}

static bool port_alloc(serial_port_t *p) {
    p->line = (char *)ser_alloc(LINE_BUF_SZ);
    p->smp_rx = (smp_serial_rx_t *)ser_alloc(sizeof(smp_serial_rx_t));
    if (!p->line || !p->smp_rx) {
        free(p->line);
        free(p->smp_rx);
        p->line = NULL;
        p->smp_rx = NULL;
        return false;
    }
    smp_serial_rx_reset(p->smp_rx);
    return true;
}

void serial_cli_init(void) {
    if (s_usb.ready) return;
    if (!s_tx_mu) s_tx_mu = xSemaphoreCreateMutex();
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t cfg = {
            .tx_buffer_size = USB_TX_BUF,
            .rx_buffer_size = USB_RX_BUF,
        };
        if (usb_serial_jtag_driver_install(&cfg) == ESP_OK && port_alloc(&s_usb)) {
            s_usb.ready = true;
            s_orig_vprintf = esp_log_set_vprintf(log_vprintf);
        }
    } else if (port_alloc(&s_usb)) {
        s_usb.ready = true;
        s_orig_vprintf = esp_log_set_vprintf(log_vprintf);
    }
#ifdef USB_SERIAL_JTAG_SERIAL_TIMEOUT_EN
    /* Auto-clear unread host->chip EP1 OUT packets after ~500 ms so a panic or
     * hang never leaves Linux cdc_acm stuck in Bulk OUT NAK (esptool Write timeout).
     * Persists across esp_rom_software_reset_cpu() because USJ is not reset. */
    USB_SERIAL_JTAG.serial_ep_timeout1.serial_timeout_max = 24000000u;
    USB_SERIAL_JTAG.serial_ep_timeout0.serial_timeout_en = 1u;
#endif
#if CONFIG_BTGW_SERIAL_UART
    if (!s_uart.ready) {
        uart_config_t ucfg = {
            .baud_rate = CONFIG_BTGW_SERIAL_UART_BAUD,
            .data_bits = UART_DATA_8_BITS,
            .parity = UART_PARITY_DISABLE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
            .source_clk = UART_SCLK_DEFAULT,
        };
        if (uart_driver_install(CONFIG_BTGW_SERIAL_UART_PORT, USB_RX_BUF, USB_TX_BUF, 0, NULL, 0) == ESP_OK) {
            uart_param_config(CONFIG_BTGW_SERIAL_UART_PORT, &ucfg);
            int txp = CONFIG_BTGW_SERIAL_UART_TX_GPIO >= 0 ? CONFIG_BTGW_SERIAL_UART_TX_GPIO : UART_PIN_NO_CHANGE;
            int rxp = CONFIG_BTGW_SERIAL_UART_RX_GPIO >= 0 ? CONFIG_BTGW_SERIAL_UART_RX_GPIO : UART_PIN_NO_CHANGE;
            uart_set_pin(CONFIG_BTGW_SERIAL_UART_PORT, txp, rxp, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
            if (port_alloc(&s_uart)) {
                s_uart.is_uart = true;
                s_uart.ready = true;
            }
        }
    }
#endif
}

bool serial_cli_poll(void) {
    uint8_t buf[128];
    bool rx_any = false;
    uint32_t now_ms = ser_now_ms();
    if (s_usb.ready) {
        if (!usb_serial_jtag_is_connected()) {
            if (s_usb.mode != SERIAL_MODE_CLI || s_usb.len > 0 || s_usb.drop ||
                (s_usb.smp_rx && s_usb.smp_rx->active)) {
                port_deactivate_rpc(&s_usb);
            }
        } else {
            for (int iter = 0; iter < 16; iter++) {
                int n = usb_serial_jtag_read_bytes(buf, sizeof buf, 0);
                if (n <= 0) break;
                rx_any = true;
                if (s_usb.mode == SERIAL_MODE_RPC) pipe_health_on_rx(&s_usb.health, now_ms);
                feed_bytes(&s_usb, buf, n);
            }
            if (s_usb.mode == SERIAL_MODE_RPC &&
                pipe_health_poll(&s_usb.health, now_ms, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS)) {
                port_deactivate_rpc(&s_usb);
            }
        }
    }
#if CONFIG_BTGW_SERIAL_UART
    if (s_uart.ready) {
        for (int iter = 0; iter < 16; iter++) {
            int n = uart_read_bytes(CONFIG_BTGW_SERIAL_UART_PORT, buf, sizeof buf, 0);
            if (n <= 0) break;
            rx_any = true;
            if (s_uart.mode == SERIAL_MODE_RPC) pipe_health_on_rx(&s_uart.health, now_ms);
            feed_bytes(&s_uart, buf, n);
        }
        if (s_uart.mode == SERIAL_MODE_RPC &&
            pipe_health_poll(&s_uart.health, now_ms, PIPE_RX_IDLE_TIMEOUT_MS, PIPE_TX_STALL_MS)) {
            port_deactivate_rpc(&s_uart);
        }
    }
#endif
    int64_t now = esp_timer_get_time();
    if (rx_any) s_last_act_us = now;
    return s_last_act_us != 0 && (now - s_last_act_us) < 250000LL;
}
