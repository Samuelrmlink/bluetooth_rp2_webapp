#include "serial_cli.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "driver/usb_serial_jtag.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"

#include "cfg_wifi.h"
#include "wifi_sta.h"

static bool s_ready;
static char s_line[160];
static size_t s_len;

static void cli_printf(const char *fmt, ...) {
    char out[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, sizeof out, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if ((size_t)n >= sizeof out) n = (int)(sizeof out - 1);
    usb_serial_jtag_write_bytes((const uint8_t *)out, (size_t)n, pdMS_TO_TICKS(20));
}

/* Split a command line into argv[], supporting single or double quotes so
 * SSIDs/passwords with spaces (e.g. "Interactive 5ghz") work cleanly. */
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

static void cmd_wifi_status(void) {
    char ip[16] = "";
    wifi_ip(ip, sizeof ip);
    const char *ssid = wifi_current_ssid();
    cli_printf("wifi: mode=%s link=%s ssid='%s' ip=%s saved=%d\r\n",
               cfg_mode(),
               wifi_has_addr() ? "up" : "down",
               (ssid && ssid[0]) ? ssid : "(none)",
               ip[0] ? ip : "(none)",
               cfg_net_count());
}

static void cmd_wifi_list(void) {
    int n = cfg_net_count();
    const char *cur = wifi_current_ssid();
    cli_printf("saved networks (%d):\r\n", n);
    for (int i = 0; i < n; i++) {
        char ssid[CFG_SSID_MAX + 1];
        if (cfg_net_at(i, ssid, sizeof ssid, NULL, 0)) {
            bool active = cur && cur[0] && !strcmp(cur, ssid);
            cli_printf("  [%d] %s %s\r\n", i, active ? "*" : " ", ssid);
        }
    }
}

static void handle_line(char *line) {
    char *argv[6];
    int argc = split_args(line, argv, 6);
    if (argc == 0) return;

    if (!strcmp(argv[0], "help") || !strcmp(argv[0], "?")) {
        cli_printf("commands:\r\n"
                   "  wifi [status]                 - show Wi-Fi status & IP\r\n"
                   "  wifi list                     - list saved networks\r\n"
                   "  wifi add <ssid> [psk]         - save network without switching\r\n"
                   "  wifi join <ssid> [psk]        - save (if psk given) & join now\r\n"
                   "  wifi forget <ssid>            - remove saved network\r\n"
                   "  wifi mode <auto|sta|ap|both|off>\r\n"
                   "  reboot                        - restart device\r\n"
                   "(quote SSIDs/PSKs containing spaces)\r\n");
        return;
    }

    if (!strcmp(argv[0], "reboot")) {
        cli_printf("rebooting...\r\n");
        cfg_tick();
        esp_restart();
        return;
    }

    if (!strcmp(argv[0], "wifi")) {
        if (argc == 1 || !strcmp(argv[1], "status")) {
            cmd_wifi_status();
            return;
        }
        if (!strcmp(argv[1], "list")) {
            cmd_wifi_list();
            return;
        }
        if (!strcmp(argv[1], "add")) {
            if (argc < 3) {
                cli_printf("usage: wifi add <ssid> [psk]\r\n");
                return;
            }
            const char *psk = (argc >= 4) ? argv[3] : "";
            if (!cfg_net_upsert(argv[2], psk)) {
                cli_printf("error: refused ssid/psk (psk must be empty or 8..63 chars)\r\n");
                return;
            }
            cfg_tick();
            cli_printf("saved '%s' (%d network(s) stored)\r\n", argv[2], cfg_net_count());
            return;
        }
        if (!strcmp(argv[1], "join")) {
            if (argc < 3) {
                cli_printf("usage: wifi join <ssid> [psk]\r\n");
                return;
            }
            const char *psk = (argc >= 4) ? argv[3] : NULL;
            if (!wifi_join(argv[2], psk)) {
                cli_printf("error: join failed (check ssid/psk or save it first)\r\n");
                return;
            }
            cfg_tick();
            cli_printf("joining '%s'...\r\n", argv[2]);
            return;
        }
        if (!strcmp(argv[1], "forget")) {
            if (argc < 3) {
                cli_printf("usage: wifi forget <ssid>\r\n");
                return;
            }
            bool had = cfg_net_forget(argv[2]);
            cfg_tick();
            cli_printf("%s '%s'\r\n", had ? "forgot" : "not found:", argv[2]);
            return;
        }
        if (!strcmp(argv[1], "mode")) {
            if (argc < 3) {
                cli_printf("mode=%s\r\n", cfg_mode());
                return;
            }
            if (!cfg_set_mode(argv[2])) {
                cli_printf("error: mode must be auto|sta|ap|both|off\r\n");
                return;
            }
            cfg_tick();
            wifi_apply_cfg();
            cli_printf("mode=%s\r\n", cfg_mode());
            return;
        }
        cli_printf("unknown wifi subcommand '%s' (try 'help')\r\n", argv[1]);
        return;
    }

    cli_printf("unknown command '%s' (try 'help')\r\n", argv[0]);
}

void serial_cli_init(void) {
    if (s_ready) return;
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t cfg = {
            .tx_buffer_size = 256,
            .rx_buffer_size = 256,
        };
        if (usb_serial_jtag_driver_install(&cfg) != ESP_OK) return;
    }
    s_ready = true;
}

void serial_cli_poll(void) {
    if (!s_ready) return;
    uint8_t buf[64];
    int n = usb_serial_jtag_read_bytes(buf, sizeof buf, 0);
    for (int i = 0; i < n; i++) {
        char c = (char)buf[i];
        if (c == '\r' || c == '\n') {
            if (s_len > 0) {
                s_line[s_len] = '\0';
                cli_printf("\r\n");
                handle_line(s_line);
                s_len = 0;
            }
        } else if (c == 0x08 || c == 0x7f) {
            if (s_len > 0) {
                s_len--;
                cli_printf("\b \b");
            }
        } else if ((unsigned char)c >= 0x20 && s_len + 1 < sizeof s_line) {
            s_line[s_len++] = c;
            usb_serial_jtag_write_bytes((const uint8_t *)&c, 1, 0);
        }
    }
}
