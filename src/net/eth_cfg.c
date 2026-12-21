/* Ethernet addressing config. See eth_cfg.h. */
#include "net/eth_cfg.h"

#include <stdio.h>
#include <string.h>

/* Minimal JSON field readers: flat objects of strings and booleans, which is
 * all eth.config and cfg/eth.json carry. */
static const char *field(const char *json, const char *key) {
    char pat[24];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = json ? strstr(json, pat) : NULL;
    if (!p) { return NULL; }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') { p++; }
    if (*p != ':') { return NULL; }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') { p++; }
    return p;
}

static bool get_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = field(json, key);
    if (!p || *p != '"') { return false; }
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (n + 1 >= cap) { return false; }
        out[n++] = *p++;
    }
    if (*p != '"') { return false; }
    out[n] = 0;
    return true;
}

static bool get_bool(const char *json, const char *key, bool *out) {
    const char *p = field(json, key);
    if (!p) { return false; }
    if (strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static bool parse_ip4(const char *s, uint8_t out[4]) {
    unsigned v[4];
    char tail;
    if (sscanf(s, "%u.%u.%u.%u%c", &v[0], &v[1], &v[2], &v[3], &tail) != 4) { return false; }
    for (int i = 0; i < 4; i++) {
        if (v[i] > 255) { return false; }
        out[i] = (uint8_t)v[i];
    }
    return true;
}

static bool zero(const uint8_t a[4]) { return !(a[0] | a[1] | a[2] | a[3]); }

static uint32_t u32(const uint8_t a[4]) {
    return ((uint32_t)a[0] << 24) | ((uint32_t)a[1] << 16) | ((uint32_t)a[2] << 8) | a[3];
}

static bool mask_ok(const uint8_t m[4]) {
    uint32_t v = u32(m);
    return v != 0 && ((~v + 1) & ~v) == 0;
}

/* Optional address field: absent/empty -> 0.0.0.0; present -> must parse. */
static bool opt_ip(const char *json, const char *key, uint8_t out[4]) {
    char s[24];
    memset(out, 0, 4);
    if (!get_str(json, key, s, sizeof s) || !s[0]) { return true; }
    return parse_ip4(s, out);
}

void eth_cfg_default(eth_cfg_t *c) {
    memset(c, 0, sizeof *c);
    c->mode = ETH_MODE_DHCP;
}

const char *eth_mode_name(eth_mode_t m) {
    return m == ETH_MODE_MANUAL ? "manual" : m == ETH_MODE_SERVER ? "server" : "dhcp";
}

bool eth_cfg_parse(const char *json, eth_cfg_t *out, const char **why) {
    eth_cfg_t c;
    eth_cfg_default(&c);
    char mode[12] = "dhcp";
    if (field(json, "mode") && !get_str(json, "mode", mode, sizeof mode)) {
        *why = "mode is dhcp, manual or server"; return false;
    }
    if (!opt_ip(json, "ip", c.ip) || !opt_ip(json, "mask", c.mask) ||
        !opt_ip(json, "gw", c.gw) || !opt_ip(json, "dns", c.dns)) {
        *why = "an address field is not a dotted IPv4 address"; return false;
    }
    bool b;
    if (get_bool(json, "dhcp_router", &b)) { c.dhcp_router = b; }

    if (strcmp(mode, "dhcp") == 0) {
        c.mode = ETH_MODE_DHCP;          /* manual fields kept, for the UI */
    } else if (strcmp(mode, "manual") == 0) {
        c.mode = ETH_MODE_MANUAL;
        if (zero(c.ip)) { *why = "manual needs a valid ip"; return false; }
        if (!mask_ok(c.mask)) { *why = "manual needs a valid mask"; return false; }
        if (!zero(c.gw) && (u32(c.gw) & u32(c.mask)) != (u32(c.ip) & u32(c.mask))) {
            *why = "gw is not on the ip/mask subnet"; return false;
        }
    } else if (strcmp(mode, "server") == 0) {
        /* The one place server mode is ever set (see eth_cfg.h). */
        c.mode = ETH_MODE_SERVER;
        static const uint8_t dip[4] = ETH_SERVER_DEFAULT_IP, dmask[4] = ETH_SERVER_DEFAULT_MASK;
        if (zero(c.ip)) { memcpy(c.ip, dip, 4); }
        if (zero(c.mask)) { memcpy(c.mask, dmask, 4); }
        if (!mask_ok(c.mask)) { *why = "server needs a valid mask"; return false; }
        /* The server hands out .16 upwards (dhcpserver.c) and owns the
         * address: a /24 or larger, and not .16-.23 itself. */
        if (u32(c.mask) > 0xFFFFFF00u) { *why = "server needs a /24 or larger subnet"; return false; }
        if (c.ip[3] == 0 || c.ip[3] == 255 || (c.ip[3] >= 16 && c.ip[3] < 24)) {
            *why = "server address must not be .0, .255 or in the .16-.23 lease range"; return false;
        }
        memset(c.gw, 0, 4);              /* e0 is no uplink in server mode */
    } else {
        *why = "mode is dhcp, manual or server"; return false;
    }
    *out = c;
    return true;
}

void eth_cfg_load(const char *json, eth_cfg_t *out) {
    const char *why = NULL;
    eth_cfg_t c;
    if (json && json[0] && eth_cfg_parse(json, &c, &why)) { *out = c; return; }
    eth_cfg_default(out);
}

static void fmt_ip(const uint8_t a[4], char *s, size_t cap) {
    if (zero(a)) { s[0] = 0; return; }
    snprintf(s, cap, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}

size_t eth_cfg_json(const eth_cfg_t *c, char *dst, size_t cap) {
    char ip[16], m[16], g[16], d[16];
    fmt_ip(c->ip, ip, sizeof ip); fmt_ip(c->mask, m, sizeof m);
    fmt_ip(c->gw, g, sizeof g); fmt_ip(c->dns, d, sizeof d);
    return (size_t)snprintf(dst, cap,
        "{\"mode\":\"%s\",\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\",\"dns\":\"%s\",\"dhcp_router\":%s}",
        eth_mode_name(c->mode), ip, m, g, d, c->dhcp_router ? "true" : "false");
}

static void fmt_ip_always(const uint8_t a[4], char *s, size_t cap) {
    snprintf(s, cap, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
}

size_t eth_status_fmt_json(char *dst, size_t cap, const eth_status_info_t *st) {
    if (!dst || cap == 0u || !st) { return 0u; }
    char ip[16], m[16], g[16], d[16], cip[16], cm[16], cg[16];
    fmt_ip_always(st->ip, ip, sizeof ip);
    fmt_ip_always(st->mask, m, sizeof m);
    fmt_ip_always(st->gw, g, sizeof g);
    fmt_ip(st->cfg.dns, d, sizeof d);
    fmt_ip(st->cfg.ip, cip, sizeof cip);
    fmt_ip(st->cfg.mask, cm, sizeof cm);
    fmt_ip(st->cfg.gw, cg, sizeof cg);
    const uint8_t *mac = st->mac;
    int n = snprintf(dst, cap,
        "{\"present\":%s,\"link\":%s,\"speed\":%d,\"duplex\":\"%s\","
        "\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"mode\":\"%s\","
        "\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\",\"dns\":\"%s\",\"dhcp_state\":%d,"
        "\"cfg\":{\"ip\":\"%s\",\"mask\":\"%s\",\"gw\":\"%s\",\"dns\":\"%s\"},"
        "\"rx_frames\":%lu,\"tx_frames\":%lu,\"rx_bytes\":%lu,\"tx_bytes\":%lu,"
        "\"rx_dropped\":%lu,\"rx_nomem\":%lu,\"tx_dropped\":%lu,\"txq_full\":%lu,"
        "\"resyncs\":%lu,\"tx_timeouts\":%lu,\"bus_busy\":%lu,"
        "\"addr_source\":\"%s\",\"link_local_starts\":%lu,\"leases\":%lu,\"dhcp_router\":%s,"
        "\"is_default_route\":%s}",
        st->present ? "true" : "false",
        st->link_up ? "true" : "false",
        st->speed,
        st->link_up ? (st->full_duplex ? "full" : "half") : "",
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        eth_mode_name(st->cfg.mode),
        st->present ? ip : "",
        st->present ? m : "",
        st->present ? g : "",
        d,
        st->dhcp_state,
        cip, cm, cg, d,
        (unsigned long)st->rx_frames, (unsigned long)st->tx_frames,
        (unsigned long)st->rx_bytes, (unsigned long)st->tx_bytes,
        (unsigned long)st->rx_dropped, (unsigned long)st->rx_nomem,
        (unsigned long)st->tx_dropped, (unsigned long)st->txq_full,
        (unsigned long)st->resyncs, (unsigned long)st->tx_timeouts,
        (unsigned long)st->bus_busy,
        st->addr_source ? st->addr_source : "none",
        (unsigned long)st->link_local_starts, (unsigned long)st->leases,
        st->cfg.dhcp_router ? "true" : "false",
        st->is_default_route ? "true" : "false");
    if (n < 0) { dst[0] = '\0'; return 0u; }
    return (size_t)n;
}

size_t eth_state_fmt_json(char *dst, size_t cap, bool present, bool link_up, const uint8_t ip[4]) {
    if (!dst || cap == 0u) { return 0u; }
    char ips[16] = "0.0.0.0";
    if (ip) { fmt_ip_always(ip, ips, sizeof ips); }
    int n = snprintf(dst, cap, "{\"present\":%s,\"link\":%s,\"ip\":\"%s\"}",
                     present ? "true" : "false", link_up ? "true" : "false", ips);
    if (n < 0) { dst[0] = '\0'; return 0u; }
    return (size_t)n;
}

bool eth_ll_due(eth_mode_t mode, bool link, bool have_lease, bool ll_active,
                uint32_t since_ms, uint32_t now_ms) {
    return mode == ETH_MODE_DHCP && link && !have_lease && !ll_active &&
           (uint32_t)(now_ms - since_ms) >= ETH_LL_AFTER_MS;
}

bool eth_dhcp_kick_due(eth_mode_t mode, bool ll_active, bool have_lease,
                       uint32_t last_kick_ms, uint32_t now_ms) {
    return mode == ETH_MODE_DHCP && ll_active && !have_lease &&
           (uint32_t)(now_ms - last_kick_ms) >= ETH_DHCP_KICK_MS;
}
