#include "api/topic_mask.h"

#include <string.h>

static const char *const k_names[TOPIC_COUNT] = {
    [TOPIC_IDX_SYS]      = "sys",
    [TOPIC_IDX_TEL]      = "tel",
    [TOPIC_IDX_SCAN]     = "scan",
    [TOPIC_IDX_GATT]     = "gatt",
    [TOPIC_IDX_SECURITY] = "security",
    [TOPIC_IDX_PROFILE]  = "profile",
    [TOPIC_IDX_FS]       = "fs",
    [TOPIC_IDX_PEX]      = "pex_meta",
    [TOPIC_IDX_MDNS]     = "mdns",
    [TOPIC_IDX_NET]      = "net",
    [TOPIC_IDX_LOG]      = "log",
    [TOPIC_IDX_SCRIPT]   = "script",
    [TOPIC_IDX_CLASSIC]  = "classic",
    [TOPIC_IDX_GATT_RAW] = "gatt_raw",
};

static bool prefix_eq(const char *s, size_t len, const char *p) {
    size_t plen = strlen(p);
    if (len < plen) return false;
    if (memcmp(s, p, plen) != 0) return false;
    return len == plen || s[plen] == '.';
}

uint16_t topic_mask_bit_n(const char *topic, size_t len) {
    if (!topic || len == 0) return TOPIC_BIT_SYS;

    /* Fast dispatch on first character to keep hot emit path tiny. */
    switch (topic[0]) {
    case 'b':
        if (prefix_eq(topic, len, "bt"))   return TOPIC_BIT_SYS;
        if (prefix_eq(topic, len, "bond")) return TOPIC_BIT_SECURITY;
        break;
    case 'c':
        if (prefix_eq(topic, len, "char"))     return TOPIC_BIT_GATT;
        if (prefix_eq(topic, len, "classic"))  return TOPIC_BIT_CLASSIC;
        if (prefix_eq(topic, len, "crashlog")) return TOPIC_BIT_SYS;
        if (prefix_eq(topic, len, "console"))  return TOPIC_BIT_LOG;
        break;
    case 'd':
        if (prefix_eq(topic, len, "dev"))  return TOPIC_BIT_SYS;
        if (prefix_eq(topic, len, "desc")) return TOPIC_BIT_GATT;
        break;
    case 'e':
        if (prefix_eq(topic, len, "eth")) return TOPIC_BIT_NET;
        break;
    case 'f':
        if (prefix_eq(topic, len, "fs")) return TOPIC_BIT_FS;
        break;
    case 'g':
        if (prefix_eq(topic, len, "gatt_raw")) return TOPIC_BIT_GATT_RAW;
        if (prefix_eq(topic, len, "gatt"))     return TOPIC_BIT_GATT;
        break;
    case 'l':
        if (prefix_eq(topic, len, "log"))    return TOPIC_BIT_LOG;
        if (prefix_eq(topic, len, "lua"))    return TOPIC_BIT_SCRIPT;
        if (prefix_eq(topic, len, "launch")) return TOPIC_BIT_SYS;
        break;
    case 'm':
        if (prefix_eq(topic, len, "mdns")) return TOPIC_BIT_MDNS;
        break;
    case 'n':
        if (prefix_eq(topic, len, "net") || prefix_eq(topic, len, "nap"))
            return TOPIC_BIT_NET;
        if (prefix_eq(topic, len, "notify"))
            return TOPIC_BIT_GATT;
        break;
    case 'o':
        if (prefix_eq(topic, len, "ota")) return TOPIC_BIT_SYS;
        break;
    case 'p':
        if (prefix_eq(topic, len, "profile"))  return TOPIC_BIT_PROFILE;
        if (prefix_eq(topic, len, "pex_meta")) return TOPIC_BIT_PEX;
        if (prefix_eq(topic, len, "pex"))      return TOPIC_BIT_PEX;
        if (prefix_eq(topic, len, "peer"))     return TOPIC_BIT_MDNS;
        if (prefix_eq(topic, len, "pair"))     return TOPIC_BIT_SECURITY;
        break;
    case 's':
        if (prefix_eq(topic, len, "sys"))    return TOPIC_BIT_SYS;
        if (prefix_eq(topic, len, "scan"))   return TOPIC_BIT_SCAN;
        if (prefix_eq(topic, len, "script")) return TOPIC_BIT_SCRIPT;
        if (prefix_eq(topic, len, "sd"))     return TOPIC_BIT_FS;
        if (prefix_eq(topic, len, "sec") || prefix_eq(topic, len, "security"))
            return TOPIC_BIT_SECURITY;
        if (prefix_eq(topic, len, "svc")) return TOPIC_BIT_GATT;
        break;
    case 't':
        if (prefix_eq(topic, len, "tel")) return TOPIC_BIT_TEL;
        break;
    case 'u':
        if (prefix_eq(topic, len, "ui"))     return TOPIC_BIT_PEX;
        if (prefix_eq(topic, len, "uplink")) return TOPIC_BIT_NET;
        break;
    case 'w':
        if (prefix_eq(topic, len, "wifi") || prefix_eq(topic, len, "wg"))
            return TOPIC_BIT_NET;
        break;
    default:
        break;
    }
    /* Custom PEX module topics are NOT lumped into TOPIC_BIT_PEX under v2;
     * they must pass per-module firewall checks via pipe_sub. */
    return 0;
}

uint16_t topic_mask_bit(const char *topic) {
    return topic ? topic_mask_bit_n(topic, strlen(topic)) : TOPIC_BIT_SYS;
}

uint16_t topic_mask_name(const char *name, size_t len) {
    if (!name || len == 0) return 0;
    if (len == 3 && memcmp(name, "all", 3) == 0) return TOPIC_MASK_ALL;
    if (len == 1 && name[0] == '*') return TOPIC_MASK_ALL;
    if (len == 4 && memcmp(name, "none", 4) == 0) return 0;
    if (len == 3 && memcmp(name, "pex", 3) == 0) return TOPIC_BIT_PEX;
    for (unsigned i = 0; i < TOPIC_COUNT; i++) {
        size_t nlen = strlen(k_names[i]);
        if (len == nlen && memcmp(name, k_names[i], nlen) == 0)
            return (uint16_t)(1u << i);
    }
    /* Accept full core topic strings or prefixes like "scan.device" / "wifi.*". */
    while (len > 0 && (name[len - 1] == '*' || name[len - 1] == '.')) len--;
    if (len == 0) return TOPIC_MASK_ALL;
    return topic_mask_bit_n(name, len);
}

const char *topic_mask_idx_name(unsigned idx) {
    return (idx < TOPIC_COUNT) ? k_names[idx] : NULL;
}

bool topic_mask_idx_is_high_rate(unsigned idx) {
    switch (idx) {
    case TOPIC_IDX_TEL:
    case TOPIC_IDX_SCAN:
    case TOPIC_IDX_GATT:
    case TOPIC_IDX_PROFILE:
    case TOPIC_IDX_LOG:
    case TOPIC_IDX_CLASSIC:
    case TOPIC_IDX_GATT_RAW:
        return true;
    default:
        return false;
    }
}

uint16_t topic_mask_from_json(const char *json, size_t len) {
    if (!json || len < 10) return 0;
    size_t scan = len < 160 ? len : 160;
    for (size_t i = 0; i + 7 < scan; i++) {
        if (json[i] == '"' && memcmp(json + i, "\"evt\"", 5) == 0) {
            size_t j = i + 5;
            while (j < len && (json[j] == ' ' || json[j] == '\t' || json[j] == ':')) j++;
            if (j < len && json[j] == '"') {
                size_t start = ++j;
                while (j < len && json[j] != '"' && json[j] != '\\') j++;
                if (j > start && j < len && json[j] == '"')
                    return topic_mask_bit_n(json + start, j - start);
            }
        }
    }
    return 0;
}

uint16_t topic_mask_parse_array(const char *json_arr, size_t len) {
    if (!json_arr || len == 0) return 0;
    uint16_t mask = 0;
    size_t i = 0;
    while (i < len) {
        while (i < len && json_arr[i] != '"') i++;
        if (i >= len) break;
        size_t start = ++i;
        while (i < len && json_arr[i] != '"' && json_arr[i] != '\\') i++;
        if (i > start) mask |= topic_mask_name(json_arr + start, i - start);
        if (i < len) i++;
    }
    return mask;
}

size_t topic_mask_format_json(uint16_t mask, char *buf, size_t cap) {
    if (!buf || cap == 0) return 0;
    size_t pos = 0;
    if (cap < 3) {
        buf[0] = '\0';
        return 0;
    }
    buf[pos++] = '[';
    bool first = true;
    for (unsigned i = 0; i < TOPIC_COUNT; i++) {
        if (!(mask & (1u << i))) continue;
        const char *name = k_names[i];
        size_t nlen = strlen(name);
        size_t need = (first ? 0 : 1) + nlen + 2 + 2;
        if (pos + need > cap) break;
        if (!first) buf[pos++] = ',';
        buf[pos++] = '"';
        memcpy(buf + pos, name, nlen);
        pos += nlen;
        buf[pos++] = '"';
        first = false;
    }
    buf[pos++] = ']';
    buf[pos] = '\0';
    return pos;
}
