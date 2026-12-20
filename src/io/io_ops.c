/*
 * The I/O subsystems as one registry module: gpio, adc, pwm, i2c, spi, uart.
 *
 * Each is independently Kconfig-gated, and sys.info reports what actually
 * linked, so a client discovers capabilities rather than assuming them.
 * I2C and SPI exist mostly for driver bring-up -- i2c.scan is the reason --
 * so a deployed build that does not need them can drop them and reclaim flash.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "api/ops.h"
#include "io/pins.h"
#include "io/pio_res.h"
#include "net/ws.h"
#include "autoconf.h"
#if CONFIG_PEX
#include "pex/pex_gw.h"
#endif

#include "hardware/gpio.h"
#include "hardware/pwm.h"
#if CONFIG_IO_ADC
#include "hardware/adc.h"
#endif
#if CONFIG_IO_I2C
#include "hardware/i2c.h"
#endif
#if CONFIG_IO_SPI
#include "io/spibus.h"
#endif
#if CONFIG_IO_UART
#include "hardware/uart.h"
#endif
#if CONFIG_IO_PWM
#include "hardware/pwm.h"
#endif

#if CONFIG_IO_PINS

/* One pin object is well under 80 bytes. The map has to fit in one websocket
 * frame, envelope included, or the reply is dropped whole. */
enum { IO_PIN_JSON = 80 };
static char io_buf[PIN_COUNT * IO_PIN_JSON + 64];
_Static_assert(sizeof io_buf + 64 <= WS_TX_MAX, "io reply exceeds one websocket frame");
#if CONFIG_IO_I2C || CONFIG_IO_SPI
static uint8_t io_bus_tx[256], io_bus_rx[256];
#endif

static bool pin_arg(const char *p, long *out) {
    return api_json_int(p, "pin", out) && *out >= 0 && *out < PIN_COUNT;
}

/* Delegate an I/O op to mcu_commander ("mcu.io") when params contains
 * "target" (any value other than "" or "local"), so a connected target MCU
 * transparently extends BTGW's existing gpio / spi / i2c APIs. */
static bool io_delegate_target(const char *kind, const char *op_name,
                               const char *params, api_reply_fn reply, void *ctx, long id) {
    char tgt[32] = "";
    if (!params || !api_json_str(params, "target", tgt, sizeof tgt) ||
        !tgt[0] || strcmp(tgt, "local") == 0) {
        return false;
    }
#if CONFIG_PEX
    const char *p = params;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
    if (*p == '{') {
        const char *inner = p + 1;
        while (*inner == ' ' || *inner == '\t' || *inner == '\r' || *inner == '\n') { inner++; }
        if (*inner == '}') {
            snprintf(io_buf, sizeof io_buf, "{\"kind\":\"%s\",\"op\":\"%s\"}", kind, op_name);
        } else {
            snprintf(io_buf, sizeof io_buf, "{\"kind\":\"%s\",\"op\":\"%s\",%s", kind, op_name, inner);
        }
    } else {
        snprintf(io_buf, sizeof io_buf, "{\"kind\":\"%s\",\"op\":\"%s\"}", kind, op_name);
    }
    if (!pex_gw_dispatch("mcu.io", io_buf, reply, ctx, id)) {
        api_reply_err(reply, ctx, id, "not_running",
                      "target I/O requires the mcu_commander PEX module to be running");
    }
    return true;
#else
    (void)kind; (void)op_name;
    api_reply_err(reply, ctx, id, "not_supported", "PEX disabled in this build");
    return true;
#endif
}

/* --- pins ---------------------------------------------------------------- */
static void op_pins_map(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    size_t n = (size_t)snprintf(io_buf, sizeof(io_buf), "{\"pins\":");
    n += pins_map_json(io_buf + n, sizeof(io_buf) - n);
    snprintf(io_buf + n, sizeof(io_buf) - n, "}");
    api_reply_ok(reply, ctx, id, io_buf);
}

static void op_pins_claim(const char *params, api_reply_fn reply, void *ctx, long id) {
    long pin;
    if (!pin_arg(params, &pin)) { api_reply_err(reply, ctx, id, "bad_request", "need \"pin\""); return; }
    const char *err = "unknown";
    if (!pins_claim((uint8_t)pin, PIN_FN_GPIO, PIN_OWNER_API, "", &err)) {
        api_reply_err(reply, ctx, id, "claim_refused", err); return;
    }
    api_reply_ok(reply, ctx, id, "{\"claimed\":true}");
}

static void op_pins_release(const char *params, api_reply_fn reply, void *ctx, long id) {
    long pin;
    if (!pin_arg(params, &pin)) { api_reply_err(reply, ctx, id, "bad_request", "need \"pin\""); return; }
    const char *err = "unknown";
    if (!pins_release((uint8_t)pin, &err)) { api_reply_err(reply, ctx, id, "release_failed", err); return; }
    api_reply_ok(reply, ctx, id, "{\"released\":true}");
}

/* --- gpio ---------------------------------------------------------------- */
#if CONFIG_IO_GPIO
static void op_gpio_set(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (io_delegate_target("gpio", "set", params, reply, ctx, id)) { return; }
    long pin; bool level = false;
    if (!pin_arg(params, &pin) || !api_json_bool(params, "value", &level)) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"pin\" and \"value\""); return;
    }
    if (pins_is_reserved((uint8_t)pin)) {
        api_reply_err(reply, ctx, id, "reserved", "that pin is reserved by a system driver"); return;
    }
    gpio_init((uint)pin);
    gpio_set_dir((uint)pin, GPIO_OUT);
    gpio_put((uint)pin, level);
    api_reply_ok(reply, ctx, id, "{\"ok\":true}");
}

static void op_gpio_get(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (io_delegate_target("gpio", "get", params, reply, ctx, id)) { return; }
    long pin;
    if (!pin_arg(params, &pin)) { api_reply_err(reply, ctx, id, "bad_request", "need \"pin\""); return; }
    if (pins_is_reserved((uint8_t)pin)) {
        api_reply_err(reply, ctx, id, "reserved", "that pin is reserved by a system driver"); return;
    }
    gpio_init((uint)pin);
    gpio_set_dir((uint)pin, GPIO_IN);
    char pull[8] = "none";
    api_json_str(params, "pull", pull, sizeof(pull));
    gpio_set_pulls((uint)pin, strcmp(pull, "up") == 0, strcmp(pull, "down") == 0);
    char r[48];
    snprintf(r, sizeof(r), "{\"value\":%s}", gpio_get((uint)pin) ? "true" : "false");
    api_reply_ok(reply, ctx, id, r);
}
#endif

/* --- adc ----------------------------------------------------------------- */
#if CONFIG_IO_ADC
static const char *adc_reserved_tag(unsigned pin) {
    if (pin >= PIN_COUNT || !pins_is_reserved((uint8_t)pin)) { return NULL; }
    const char *owner = pins_reserved_by((uint8_t)pin);
    if (owner && strcmp(owner, "cyw43") == 0) { return "radio"; }
    return owner && owner[0] ? owner : "reserved";
}

static void op_adc_read(const char *params, api_reply_fn reply, void *ctx, long id) {
    /* Omitted channel reads the die sensor. Its number is the last mux input,
     * which is 4 on RP2040/RP2350A and 8 on RP2350B. */
    long ch = ADC_TEMPERATURE_CHANNEL_NUM;
    (void)api_json_int(params, "channel", &ch);
    if (ch < 0 || ch >= (long)NUM_ADC_CHANNELS) {
        api_reply_err(reply, ctx, id, "bad_request", "no such ADC channel (see io.caps)");
        return;
    }
    pins_init();
    adc_init();
    if (ch == (long)ADC_TEMPERATURE_CHANNEL_NUM) {
        adc_set_temp_sensor_enabled(true);
    } else {
        uint pin = ADC_BASE_PIN + (uint)ch;
        /* Refuse only a pin this board has reserved. On a Pico W that is the
         * CYW43 clock (GPIO 29, ADC3). An RP2350B's inputs start at GPIO 40,
         * so the radio pin is not one of them. */
        if (pin < PIN_COUNT && pins_is_reserved((uint8_t)pin)) {
            const char *owner = pins_reserved_by((uint8_t)pin);
            api_reply_err(reply, ctx, id, "reserved",
                          owner && strcmp(owner, "cyw43") == 0
                              ? "that ADC pin is owned by the radio on this board"
                              : "that ADC pin is reserved on this board");
            return;
        }
        adc_gpio_init(pin);
    }
    adc_select_input((uint)ch);
    uint16_t raw = adc_read();
    float volts = (float)raw * 3.3f / (float)(ADC_RESULT_BITS + 1u);
    char r[160];
    if (ch == (long)ADC_TEMPERATURE_CHANNEL_NUM) {
        /* RP2350 datasheet conversion for the on-die sensor. */
        float t = 27.0f - (volts - 0.706f) / 0.001721f;
        snprintf(r, sizeof(r), "{\"channel\":%ld,\"raw\":%u,\"volts\":%.4f,\"celsius\":%.2f}",
                 ch, raw, (double)volts, (double)t);
    } else {
        snprintf(r, sizeof(r), "{\"channel\":%ld,\"raw\":%u,\"volts\":%.4f}", ch, raw, (double)volts);
    }
    api_reply_ok(reply, ctx, id, r);
}

static void op_adc_read_all(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    pins_init();
    adc_init();
    size_t n = 0;
    int w = snprintf(io_buf, sizeof(io_buf), "{\"channels\":[");
    if (w < 0 || (size_t)w >= sizeof(io_buf)) { goto nospace; }
    n = (size_t)w;

    for (unsigned ch = 0; ch < ADC_TEMPERATURE_CHANNEL_NUM; ch++) {
        unsigned pin = ADC_BASE_PIN + ch;
        const char *tag = adc_reserved_tag(pin);
        if (tag) {
            w = snprintf(io_buf + n, sizeof(io_buf) - n,
                         "%s{\"channel\":%u,\"pin\":%u,\"reserved\":\"%s\"}",
                         ch ? "," : "", ch, pin, tag);
        } else {
            adc_gpio_init(pin);
            adc_select_input(ch);
            uint16_t raw = adc_read();
            float volts = (float)raw * 3.3f / (float)(ADC_RESULT_BITS + 1u);
            w = snprintf(io_buf + n, sizeof(io_buf) - n,
                         "%s{\"channel\":%u,\"pin\":%u,\"raw\":%u,\"volts\":%.4f}",
                         ch ? "," : "", ch, pin, raw, (double)volts);
        }
        if (w < 0 || (size_t)w >= sizeof(io_buf) - n) { goto nospace; }
        n += (size_t)w;
    }

    adc_set_temp_sensor_enabled(true);
    adc_select_input(ADC_TEMPERATURE_CHANNEL_NUM);
    uint16_t raw = adc_read();
    float volts = (float)raw * 3.3f / (float)(ADC_RESULT_BITS + 1u);
    float t = 27.0f - (volts - 0.706f) / 0.001721f;
    w = snprintf(io_buf + n, sizeof(io_buf) - n,
                 ",{\"channel\":%u,\"pin\":null,\"raw\":%u,\"volts\":%.4f,\"celsius\":%.2f,\"temp\":true}]}",
                 (unsigned)ADC_TEMPERATURE_CHANNEL_NUM, raw, (double)volts, (double)t);
    if (w < 0 || (size_t)w >= sizeof(io_buf) - n) { goto nospace; }
    api_reply_ok(reply, ctx, id, io_buf);
    return;
nospace:
    api_reply_err(reply, ctx, id, "io", "adc.read_all did not fit");
}
#endif

/* --- i2c ----------------------------------------------------------------- */
#if CONFIG_IO_I2C
static i2c_inst_t *i2c_of(long n) { return n == 1 ? i2c1 : i2c0; }

static void i2c_setup(long bus, long sda, long scl, long hz) {
    i2c_init(i2c_of(bus), (uint)hz);
    gpio_set_function((uint)sda, GPIO_FUNC_I2C);
    gpio_set_function((uint)scl, GPIO_FUNC_I2C);
    gpio_pull_up((uint)sda);
    gpio_pull_up((uint)scl);
}

static void op_i2c_scan(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (io_delegate_target("i2c", "scan", params, reply, ctx, id)) { return; }
    long bus = 0, sda = 4, scl = 5, hz = 100000;
    (void)api_json_int(params, "bus", &bus);
    (void)api_json_int(params, "sda", &sda);
    (void)api_json_int(params, "scl", &scl);
    (void)api_json_int(params, "hz", &hz);
    if (pins_is_reserved((uint8_t)sda) || pins_is_reserved((uint8_t)scl)) {
        api_reply_err(reply, ctx, id, "reserved", "sda or scl is reserved by a system driver"); return;
    }
    i2c_setup(bus, sda, scl, hz);

    size_t n = (size_t)snprintf(io_buf, sizeof(io_buf),
                                "{\"bus\":%ld,\"sda\":%ld,\"scl\":%ld,\"found\":[", bus, sda, scl);
    bool first = true;
    /* 0x08..0x77: everything outside that is reserved by the I2C spec. Every
     * transfer uses the timeout variant, so a stuck bus cannot hang the
     * cooperative loop -- which would take the radio down with it. */
    for (uint8_t a = 0x08; a <= 0x77 && n + 16 < sizeof(io_buf); a++) {
        uint8_t dummy;
        int rc = i2c_read_timeout_us(i2c_of(bus), a, &dummy, 1, false, 2000);
        if (rc >= 0) {
            n += (size_t)snprintf(io_buf + n, sizeof(io_buf) - n, "%s\"0x%02x\"", first ? "" : ",", a);
            first = false;
        }
    }
    snprintf(io_buf + n, sizeof(io_buf) - n, "]}");
    api_reply_ok(reply, ctx, id, io_buf);
}

static void op_i2c_xfer(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (io_delegate_target("i2c", "xfer", params, reply, ctx, id)) { return; }
    long bus = 0, sda = 4, scl = 5, hz = 100000, addr = -1, rx_len = 0;
    (void)api_json_int(params, "bus", &bus);
    (void)api_json_int(params, "sda", &sda);
    (void)api_json_int(params, "scl", &scl);
    (void)api_json_int(params, "hz", &hz);
    (void)api_json_int(params, "rx_len", &rx_len);
    if (!api_json_int(params, "addr", &addr) || addr < 0x08 || addr > 0x77) {
        api_reply_err(reply, ctx, id, "bad_request", "need 7-bit \"addr\" (0x08..0x77)"); return;
    }
    if (pins_is_reserved((uint8_t)sda) || pins_is_reserved((uint8_t)scl)) {
        api_reply_err(reply, ctx, id, "reserved", "sda or scl is reserved by a system driver"); return;
    }
    char hex[256] = "";
    api_json_str(params, "tx", hex, sizeof hex);
    size_t tx_len = strlen(hex) / 2;
    if (tx_len > 128u) { tx_len = 128u; }
    for (size_t i = 0; i < tx_len; i++) { unsigned b = 0; sscanf(hex + i * 2, "%2x", &b); io_bus_tx[i] = (uint8_t)b; }
    if (rx_len < 0) { rx_len = 0; }
    if ((size_t)rx_len > 128u) { rx_len = 128; }
    i2c_setup(bus, sda, scl, hz);
    if (tx_len > 0) {
        int wr = i2c_write_timeout_us(i2c_of(bus), (uint8_t)addr, io_bus_tx, tx_len, rx_len > 0, 20000);
        if (wr < 0) { api_reply_err(reply, ctx, id, "i2c_nack", "I2C write failed/NACK"); return; }
    }
    if (rx_len > 0) {
        int rd = i2c_read_timeout_us(i2c_of(bus), (uint8_t)addr, io_bus_rx, (size_t)rx_len, false, 20000);
        if (rd < 0) { api_reply_err(reply, ctx, id, "i2c_nack", "I2C read failed/NACK"); return; }
    }
    size_t n = (size_t)snprintf(io_buf, sizeof io_buf, "{\"addr\":%ld,\"rx\":\"", addr);
    for (long i = 0; i < rx_len && n + 4 < sizeof io_buf; i++) {
        n += (size_t)snprintf(io_buf + n, sizeof io_buf - n, "%02x", io_bus_rx[i]);
    }
    snprintf(io_buf + n, sizeof io_buf - n, "\"}");
    api_reply_ok(reply, ctx, id, io_buf);
}
#endif

/* --- spi -----------------------------------------------------------------
 * A one-off transfer for driver bring-up. It goes through the bus layer like
 * everything else (spibus.c is the only code allowed to touch an SPI block),
 * which refuses a bus a driver has brought up -- the W5500's, say -- and any
 * reserved pin. */
#if CONFIG_IO_SPI
static void op_spi_xfer(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (io_delegate_target("spi", "xfer", params, reply, ctx, id)) { return; }
    long bus = 0, sck = 18, mosi = 19, miso = 16, cs = 17, hz = 1000000;
    (void)api_json_int(params, "bus", &bus);
    (void)api_json_int(params, "sck", &sck);
    (void)api_json_int(params, "mosi", &mosi);
    (void)api_json_int(params, "miso", &miso);
    (void)api_json_int(params, "cs", &cs);
    (void)api_json_int(params, "hz", &hz);
    char hex[512];
    if (!api_json_str(params, "value", hex, sizeof(hex))) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"value\" as hex"); return;
    }
    size_t len = strlen(hex) / 2;
    if (len > sizeof(io_bus_tx)) { len = sizeof(io_bus_tx); }
    for (size_t i = 0; i < len; i++) { unsigned b = 0; sscanf(hex + i * 2, "%2x", &b); io_bus_tx[i] = (uint8_t)b; }

    const char *err = "unknown";
    if (!spibus_adhoc_xfer((int)bus, (int)sck, (int)mosi, (int)miso, (int)cs, (uint32_t)hz,
                           io_bus_tx, io_bus_rx, len, &err)) {
        api_reply_err(reply, ctx, id, "reserved", err); return;
    }

    size_t n = (size_t)snprintf(io_buf, sizeof(io_buf), "{\"rx\":\"");
    for (size_t i = 0; i < len && n + 4 < sizeof(io_buf); i++) {
        n += (size_t)snprintf(io_buf + n, sizeof(io_buf) - n, "%02x", io_bus_rx[i]);
    }
    snprintf(io_buf + n, sizeof(io_buf) - n, "\"}");
    api_reply_ok(reply, ctx, id, io_buf);
}

static void op_spi_buses(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    size_t n = (size_t)snprintf(io_buf, sizeof(io_buf), "{\"buses\":");
    n += spibus_status_json(io_buf + n, sizeof(io_buf) - n);
    snprintf(io_buf + n, sizeof(io_buf) - n, "}");
    api_reply_ok(reply, ctx, id, io_buf);
}
#endif

/* Read-only ledger. Claim, load, and FIFO writes stay on the PEX pio
 * group; this is only so the Hardware window can show what is taken. */
static int io_add(size_t *n, const char *fmt, ...) {
    if (*n >= sizeof io_buf) { return -1; }
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(io_buf + *n, sizeof io_buf - *n, fmt, ap);
    va_end(ap);
    if (w < 0 || (size_t)w >= sizeof io_buf - *n) { return -1; }
    *n += (size_t)w;
    return 0;
}

static void op_pio_status(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    pio_res_block_t blocks[3];
    size_t nb = 0;
    if (pio_res_stat(blocks, 3, &nb) != PIO_OK) {
        api_reply_err(reply, ctx, id, "pio", "pio stat failed");
        return;
    }
    /* One block at a time. Six programs is every machine this image runs
     * plus a strip; more than that replies with an error instead of a
     * truncated object. */
    static pio_res_prog_t rows[6];
    size_t n = 0;
    if (io_add(&n, "{\"blocks\":[") < 0) { goto nospace; }
    for (size_t i = 0; i < nb; i++) {
        size_t np = 0;
        if (pio_res_programs((int)i, rows, 6, &np) != PIO_OK) {
            api_reply_err(reply, ctx, id, "pio", "pio programs failed");
            return;
        }
        size_t show = np < 6 ? np : 6;
        const pio_res_block_t *b = &blocks[i];
        if (io_add(&n, "%s{\"pio\":%u,\"gpio_base\":%d,\"instr_used\":%u,\"instr_free\":%u,"
                    "\"instr_map\":%u,\"sm_free\":%u,\"irq_used\":%u,\"irq_lines\":%u,\"programs\":[",
                    i ? "," : "", (unsigned)i, (int)b->gpio_base, (unsigned)b->instr_used,
                    (unsigned)b->instr_free, (unsigned)b->instr_map, (unsigned)b->sm_free,
                    (unsigned)b->irq_used, (unsigned)b->irq_line_used) < 0) {
            goto nospace;
        }
        for (size_t p = 0; p < show; p++) {
            char own[24], esc[48];
            memcpy(own, rows[p].owner, sizeof own);
            own[sizeof own - 1] = 0;
            api_json_escape(esc, sizeof esc, own);
            if (io_add(&n, "%s{\"owner\":\"%s\",\"offset\":%u,\"length\":%u,\"origin\":%d,"
                        "\"sm\":%u,\"irq\":%u,\"prot\":%u}",
                        p ? "," : "", esc, (unsigned)rows[p].offset, (unsigned)rows[p].length,
                        (int)rows[p].origin, (unsigned)rows[p].sm_mask, (unsigned)rows[p].irq_flags,
                        (unsigned)rows[p].prot) < 0) {
                goto nospace;
            }
        }
        if (np > show) {
            if (io_add(&n, "],\"more\":%u}", (unsigned)(np - show)) < 0) { goto nospace; }
        } else if (io_add(&n, "]}") < 0) {
            goto nospace;
        }
    }
    if (io_add(&n, "]}") < 0) { goto nospace; }
    api_reply_ok(reply, ctx, id, io_buf);
    return;
nospace:
    api_reply_err(reply, ctx, id, "pio", "pio status did not fit");
}

/* What this chip and this image can do. Counts are the SDK's, so an
 * RP2350B build reports 48 GPIOs and 8 ADC inputs without a second table.
 * A key is absent when this image does not serve that op. uart and pwm
 * have no window yet; the chip still has them, so they stay informational. */
static const char *io_mcu(void) {
#if PICO_RP2040
    return "rp2040";
#elif defined(PICO_RP2350A) && PICO_RP2350A
    return "rp2350a";
#elif defined(PICO_RP2350)
    return "rp2350b";
#else
#error "io.caps: unknown MCU"
#endif
}

static void op_io_caps(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    pins_init();
    size_t n = 0;
    if (io_add(&n, "{\"mcu\":\"%s\",\"board\":\"%s\"", io_mcu(), PICO_BOARD) < 0) { goto nospace; }
#if CONFIG_IO_GPIO
    if (io_add(&n, ",\"gpio\":{\"count\":%u,\"ops\":[\"get\",\"set\"]}",
               (unsigned)NUM_BANK0_GPIOS) < 0) { goto nospace; }
#endif
#if CONFIG_IO_ADC
    if (io_add(&n, ",\"adc\":{\"bits\":%u,\"vref\":3.3,\"channels\":[",
               (unsigned)(ADC_RESULT_MSB + 1u)) < 0) { goto nospace; }
    for (unsigned ch = 0; ch < ADC_TEMPERATURE_CHANNEL_NUM; ch++) {
        unsigned pin = ADC_BASE_PIN + ch;
        const char *tag = adc_reserved_tag(pin);
        if (io_add(&n, "%s{\"ch\":%u,\"pin\":%u,\"label\":\"ADC%u\"%s%s%s}",
                   ch ? "," : "", ch, pin, ch,
                   tag ? ",\"reserved\":\"" : "", tag ? tag : "", tag ? "\"" : "") < 0) {
            goto nospace;
        }
    }
    if (io_add(&n, ",{\"ch\":%u,\"pin\":null,\"label\":\"temp\",\"temp\":true}]}",
               (unsigned)ADC_TEMPERATURE_CHANNEL_NUM) < 0) { goto nospace; }
#endif
    if (io_add(&n, ",\"pio\":{\"blocks\":%u,\"sm\":%u,\"instr\":%u}",
               (unsigned)NUM_PIOS, (unsigned)NUM_PIO_STATE_MACHINES,
               (unsigned)PIO_INSTRUCTION_COUNT) < 0) { goto nospace; }
#if CONFIG_IO_I2C
#ifndef PICO_DEFAULT_I2C
#define PICO_DEFAULT_I2C 0
#endif
#ifndef PICO_DEFAULT_I2C_SDA_PIN
#define PICO_DEFAULT_I2C_SDA_PIN 4
#endif
#ifndef PICO_DEFAULT_I2C_SCL_PIN
#define PICO_DEFAULT_I2C_SCL_PIN 5
#endif
    if (io_add(&n, ",\"i2c\":{\"buses\":%u,\"default\":{\"bus\":%d,\"sda\":%d,\"scl\":%d}}",
               (unsigned)NUM_I2CS, PICO_DEFAULT_I2C, PICO_DEFAULT_I2C_SDA_PIN,
               PICO_DEFAULT_I2C_SCL_PIN) < 0) { goto nospace; }
#endif
#if CONFIG_IO_SPI
    if (io_add(&n, ",\"spi\":{\"buses\":%u}", (unsigned)NUM_SPIS) < 0) { goto nospace; }
#endif
    if (io_add(&n, ",\"uart\":{\"count\":%u},\"pwm\":{\"channels\":%u},\"remote\":%s}",
               (unsigned)NUM_UARTS,
               (unsigned)(NUM_PWM_SLICES * (PWM_CHAN_B + 1u)),
#if CONFIG_PEX
               pex_gw_bus_has("mcu.io") ? "true" : "false"
#else
               "false"
#endif
               ) < 0) { goto nospace; }
    api_reply_ok(reply, ctx, id, io_buf);
    return;
nospace:
    api_reply_err(reply, ctx, id, "io", "io.caps did not fit");
}

static const op_def_t io_ops_tbl[] = {
    { "io.caps",      op_io_caps },
    { "pins.map",     op_pins_map },
    { "pins.claim",   op_pins_claim },
    { "pins.release", op_pins_release },
    { "pio.status",   op_pio_status },
#if CONFIG_IO_GPIO
    { "gpio.set",     op_gpio_set },
    { "gpio.get",     op_gpio_get },
#endif
#if CONFIG_IO_ADC
    { "adc.read",     op_adc_read },
    { "adc.read_all", op_adc_read_all },
#endif
#if CONFIG_IO_I2C
    { "i2c.scan",     op_i2c_scan },
    { "i2c.xfer",     op_i2c_xfer },
#endif
#if CONFIG_IO_SPI
    { "spi.xfer",     op_spi_xfer },
    { "spi.buses",    op_spi_buses },
#endif
    { NULL, NULL }
};

static const char *const io_topics[] = { "gpio.irq", "uart.data", NULL };
static bool io_init(void) { pins_init(); return true; }

const op_module_t op_module_io = {
    .ns = "io", .ops = io_ops_tbl, .topics = io_topics, .init = io_init
};

#endif /* CONFIG_IO_PINS */
