/* Pure-C WireGuard config parser, TAI64N encoder, and confirmation window. */
#include "net/wg_cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void wg_memzero(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0u;
    }
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

bool wg_b64_decode32(const char *in, uint8_t out[32]) {
    if (!in || !out) { return false; }
    uint32_t acc = 0;
    int bits = 0, n = 0;
    const char *p = in;
    for (; *p && *p != '='; p++) {
        int v = b64_val(*p);
        if (v < 0) { return false; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= 32) { return false; }
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    while (*p == '=') { p++; }
    return n == 32 && *p == '\0';
}

static const char *find_field(const char *json, const char *key) {
    if (!json || !key) { return NULL; }
    char pat[32];
    int pn = snprintf(pat, sizeof pat, "\"%s\"", key);
    if (pn <= 0 || (size_t)pn >= sizeof pat) { return NULL; }
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        p += (size_t)pn;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
        if (*p != ':') { continue; }
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
        return p;
    }
    return NULL;
}

static bool get_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = find_field(json, key);
    if (!p || *p != '"') { return false; }
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) { p++; }
        if (n + 1 >= cap) { return false; }
        out[n++] = *p++;
    }
    if (*p != '"') { return false; }
    out[n] = '\0';
    return true;
}

static bool get_u16(const char *json, const char *key, uint16_t *out) {
    const char *p = find_field(json, key);
    if (!p) { return false; }
    if (*p < '0' || *p > '9') { return false; }
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p || v > 65535ul) { return false; }
    *out = (uint16_t)v;
    return true;
}

static bool parse_ip4(const char *s, uint8_t out[4]) {
    if (!s || !s[0]) { return false; }
    unsigned v[4];
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &v[0], &v[1], &v[2], &v[3], &tail) != 4) {
        return false;
    }
    for (int i = 0; i < 4; i++) {
        if (v[i] > 255u) { return false; }
        out[i] = (uint8_t)v[i];
    }
    return true;
}

static bool ip_field(const char *json, const char *key, uint8_t out[4], const char *dflt) {
    char s[48];
    if (!get_str(json, key, s, sizeof s) || !s[0]) {
        if (!dflt) { return false; }
        return parse_ip4(dflt, out);
    }
    return parse_ip4(s, out);
}

bool wg_cfg_parse_json(const char *json, wg_cfg_raw_t *out, const char **err) {
    if (!out) { return false; }
    wg_memzero(out, sizeof *out);
    if (!json || !json[0]) {
        if (err) { *err = "empty wireguard config"; }
        return false;
    }

    if (!get_str(json, "private_key", out->private_key, sizeof out->private_key) || !out->private_key[0]) {
        if (err) { *err = "missing private_key"; }
        goto fail;
    }
    if (!get_str(json, "peer_public_key", out->peer_public_key, sizeof out->peer_public_key) || !out->peer_public_key[0]) {
        if (err) { *err = "missing peer_public_key"; }
        goto fail;
    }
    {
        char psk_b64[WG_KEY_B64];
        if (get_str(json, "preshared_key", psk_b64, sizeof psk_b64) && psk_b64[0]) {
            bool ok = wg_b64_decode32(psk_b64, out->psk);
            wg_memzero(psk_b64, sizeof psk_b64);
            if (!ok) {
                if (err) { *err = "preshared_key is not 32 base64 bytes"; }
                goto fail;
            }
            out->have_psk = true;
        }
    }

    if (!ip_field(json, "address", out->address, NULL)) {
        if (err) { *err = "missing or invalid address"; }
        goto fail;
    }
    if (!ip_field(json, "netmask", out->netmask, "255.255.255.0")) {
        if (err) { *err = "invalid netmask"; }
        goto fail;
    }
    if (!ip_field(json, "allowed_ip", out->allowed_ip, "0.0.0.0")) {
        if (err) { *err = "invalid allowed_ip"; }
        goto fail;
    }
    if (!ip_field(json, "allowed_mask", out->allowed_mask, "0.0.0.0")) {
        if (err) { *err = "invalid allowed_mask"; }
        goto fail;
    }
    if (!ip_field(json, "endpoint", out->endpoint, NULL)) {
        if (err) { *err = "endpoint must be an IPv4 address"; }
        goto fail;
    }

    uint16_t u16 = 0;
    out->endpoint_port = get_u16(json, "endpoint_port", &u16) ? u16 : WG_DEFAULT_PORT;
    out->listen_port   = get_u16(json, "listen_port", &u16)   ? u16 : WG_DEFAULT_PORT;
    out->keepalive     = get_u16(json, "keepalive", &u16)     ? u16 : WG_DEFAULT_KEEPALIVE;

    /* Default probe_ip: first host of our tunnel subnet (network | 0.0.0.1). */
    uint8_t dflt_probe[4] = {
        (uint8_t)(out->address[0] & out->netmask[0]),
        (uint8_t)(out->address[1] & out->netmask[1]),
        (uint8_t)(out->address[2] & out->netmask[2]),
        (uint8_t)((out->address[3] & out->netmask[3]) | 1u),
    };
    char ps[48];
    if (get_str(json, "probe_ip", ps, sizeof ps) && ps[0]) {
        if (!parse_ip4(ps, out->probe_ip)) {
            memcpy(out->probe_ip, dflt_probe, 4);
        }
    } else {
        memcpy(out->probe_ip, dflt_probe, 4);
    }
    if (memcmp(out->probe_ip, out->address, 4) == 0) {
        memset(out->probe_ip, 0, 4);
    }

    out->present = true;
    return true;

fail:
    wg_memzero(out, sizeof *out);
    return false;
}

void wg_tai64n_encode(uint64_t uptime_us, uint64_t epoch_offset_s, uint8_t out[12]) {
    uint64_t millis  = uptime_us / 1000ULL;
    uint64_t seconds = 0x400000000000000aULL + epoch_offset_s + (millis / 1000ULL);
    uint32_t nanos   = (uint32_t)((millis % 1000ULL) * 1000000ULL);
    for (int i = 0; i < 8; i++) {
        out[i] = (uint8_t)(seconds >> (56 - 8 * i));
    }
    for (int i = 0; i < 4; i++) {
        out[8 + i] = (uint8_t)(nanos >> (24 - 8 * i));
    }
}

bool wg_confirm_window_ok(uint16_t keepalive_s, uint32_t last_rx_ms,
                          bool kp_valid, uint32_t kp_ms, uint32_t now_sys_ms) {
    if (keepalive_s == 0u) { return false; }
    uint32_t last = last_rx_ms;
    if (kp_valid && (int32_t)(kp_ms - last) > 0) {
        last = kp_ms;
    }
    if (last == 0u) { return false; }
    uint32_t window = ((uint32_t)keepalive_s + WG_PASSIVE_KEEPALIVE_S + WG_CONFIRM_MARGIN_S) * 1000u;
    return (uint32_t)(now_sys_ms - last) < window;
}
