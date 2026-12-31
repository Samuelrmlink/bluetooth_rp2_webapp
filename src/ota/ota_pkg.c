/*
 * BTGW-OTA v1 (.ota.tar) zero-heap streaming package ingestion engine.
 */
#include "ota/ota_pkg.h"

#include <stdio.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("autoconf.h")
#include "autoconf.h"
#endif
#endif

#ifndef CONFIG_PEX_ALLOW_UNSIGNED
#define CONFIG_PEX_ALLOW_UNSIGNED 0
#endif

#ifndef OTA_PKG_HAS_UECC
#if defined(__has_include)
#if __has_include("uECC.h")
#define OTA_PKG_HAS_UECC 1
#else
#define OTA_PKG_HAS_UECC 0
#endif
#else
#define OTA_PKG_HAS_UECC 0
#endif
#endif

#if OTA_PKG_HAS_UECC
#include "uECC.h"
#include "ota/ota_pubkey.h"
#endif

enum {
    MEMBER_NONE     = 0,
    MEMBER_MANIFEST = 1,
    MEMBER_SIG      = 2,
    MEMBER_STEP     = 3,
};

/* ---------- Canonical enum name helpers ---------- */

static const char *const k_phase_names[] = {
    [OTA_PHASE_IDLE]             = "idle",
    [OTA_PHASE_RECEIVING]        = "receiving",
    [OTA_PHASE_VERIFYING]        = "verifying",
    [OTA_PHASE_STAGING_CFG]      = "staging_cfg",
    [OTA_PHASE_STAGING_FILES]    = "staging_files",
    [OTA_PHASE_FLASHING_FW]      = "flashing_fw",
    [OTA_PHASE_ARMING]           = "arming",
    [OTA_PHASE_ARMED]            = "armed",
    [OTA_PHASE_REBOOTING]        = "rebooting",
    [OTA_PHASE_TRIAL_BOOT]       = "trial_boot",
    [OTA_PHASE_APPLYING_CFG]     = "applying_cfg",
    [OTA_PHASE_PROBING_TBYB]     = "probing_tbyb",
    [OTA_PHASE_AWAITING_CONFIRM] = "awaiting_confirm",
    [OTA_PHASE_CONFIRMING]       = "confirming",
    [OTA_PHASE_APPLYING_DELTAS]  = "applying_deltas",
    [OTA_PHASE_INSTALLING_PEX]   = "installing_pex",
    [OTA_PHASE_FLASHING_COPROC]  = "flashing_coproc",
    [OTA_PHASE_COMPLETE]            = "complete",
    [OTA_PHASE_REVERTING]           = "reverting",
    [OTA_PHASE_ROLLING_BACK_COPROC] = "rolling_back_coproc",
    [OTA_PHASE_REVERTED]            = "reverted",
    [OTA_PHASE_ERROR]               = "error",
};

const char *ota_phase_name(ota_phase_t p) {
    if ((unsigned)p < (sizeof(k_phase_names) / sizeof(k_phase_names[0])) && k_phase_names[p]) {
        return k_phase_names[p];
    }
    return "error";
}

ota_phase_t ota_phase_from_name(const char *s) {
    if (!s) return OTA_PHASE_IDLE;
    for (size_t i = 0; i < sizeof(k_phase_names) / sizeof(k_phase_names[0]); i++) {
        if (k_phase_names[i] && strcmp(k_phase_names[i], s) == 0) {
            return (ota_phase_t)i;
        }
    }
    return OTA_PHASE_ERROR;
}

const char *ota_step_op_name(ota_step_op_t op) {
    switch (op) {
    case OTA_OP_CFG_PUT:       return "cfg_put";
    case OTA_OP_FILE_PUT:      return "file_put";
    case OTA_OP_FILE_DELTA:    return "file_delta";
    case OTA_OP_FILE_DELETE:   return "file_delete";
    case OTA_OP_PEX_INSTALL:   return "pex_install";
    case OTA_OP_PEX_UNINSTALL: return "pex_uninstall";
    case OTA_OP_COPROC_FLASH:  return "coproc_flash";
    case OTA_OP_FW_FLASH:      return "fw_flash";
    default:                   return "none";
    }
}

const char *ota_coproc_target_name(ota_coproc_target_t t) {
    switch (t) {
    case OTA_COPROC_CYW43439: return "cyw43439";
    default:                  return "esp32c6";
    }
}

ota_coproc_target_t ota_coproc_target_from_name(const char *s) {
    if (s && strcmp(s, "cyw43439") == 0) return OTA_COPROC_CYW43439;
    return OTA_COPROC_ESP32C6;
}

const char *ota_tbyb_mode_name(ota_tbyb_mode_t m) {
    switch (m) {
    case OTA_TBYB_MANUAL: return "manual";
    case OTA_TBYB_HYBRID: return "hybrid";
    default:              return "auto";
    }
}

const char *ota_gate_type_name(ota_gate_type_t g) {
    switch (g) {
    case OTA_GATE_UPLINK:      return "uplink";
    case OTA_GATE_ICMP_PING:   return "icmp_ping";
    case OTA_GATE_TCP_CONNECT: return "tcp_connect";
    case OTA_GATE_HTTP_PROBE:  return "http_probe";
    case OTA_GATE_BLE_READY:   return "ble_ready";
    case OTA_GATE_C6_READY:    return "c6_ready";
    case OTA_GATE_PIPE_CLIENT: return "pipe_client";
    default:                   return "unknown";
    }
}

const char *ota_gate_state_name(ota_gate_state_t s) {
    switch (s) {
    case OTA_GATE_PROBING: return "probing";
    case OTA_GATE_PASS:    return "pass";
    case OTA_GATE_FAIL:    return "fail";
    default:               return "pending";
    }
}

/* ---------- Hex helpers ---------- */

void ota_hex_encode(const uint8_t *src, size_t n, char *dst) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        dst[i * 2u]      = hex[(src[i] >> 4) & 0x0Fu];
        dst[i * 2u + 1u] = hex[src[i] & 0x0Fu];
    }
    dst[n * 2u] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool ota_hex_decode(const char *hex, uint8_t *dst, size_t n) {
    if (!hex || !dst) return false;
    for (size_t i = 0; i < n; i++) {
        int hi = hex_nibble(hex[i * 2u]);
        int lo = hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) return false;
        dst[i] = (uint8_t)((hi << 4) | lo);
    }
    return hex[n * 2u] == '\0';
}

/* ---------- Detection & path helpers ---------- */

bool ota_pkg_detect_ustar(const uint8_t *hdr, size_t len) {
    if (!hdr || len < 262u) return false;
    return memcmp(hdr + 257, "ustar", 5) == 0;
}

static bool valid_rel_path(const char *p) {
    if (!p || !p[0]) return false;
    size_t len = strlen(p);
    if (len >= OTA_PKG_PATH_MAX || p[0] == '/') return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x20u || c == 0x7fu || c == '\\') return false;
    }
    const char *seg = p;
    for (;;) {
        const char *sl = strchr(seg, '/');
        size_t slen = sl ? (size_t)(sl - seg) : strlen(seg);
        if (slen == 0) return false;
        if ((slen == 1 && seg[0] == '.') ||
            (slen == 2 && seg[0] == '.' && seg[1] == '.')) {
            return false;
        }
        if (!sl) return true;
        seg = sl + 1;
    }
}

static bool valid_pkg_id(const char *id) {
    if (!id || !id[0]) return false;
    size_t n = strlen(id);
    if (n > OTA_PKG_ID_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool ota_pkg_step_staged_path(uint8_t step_idx, const ota_pkg_step_t *st,
                              char *dst, size_t cap) {
    if (!st || !dst || cap == 0) return false;
    int n = -1;
    if (st->op == OTA_OP_CFG_PUT && st->phase == OTA_STEP_PHASE_PRE_REBOOT) {
        n = snprintf(dst, cap, "ota/stage/%s", st->dst);
    } else if (st->op == OTA_OP_COPROC_FLASH) {
        const char *dir = (st->coproc_target == OTA_COPROC_CYW43439) ? "fw/cyw43" : "fw/c6";
        n = snprintf(dst, cap, "%s/%s", dir,
                     st->encoding == OTA_ENC_ZLIB ? "pending.bin.z" : "pending.bin");
    } else if (st->encoding == OTA_ENC_BTGD &&
               (st->op == OTA_OP_FILE_DELTA || st->op == OTA_OP_PEX_INSTALL ||
                (st->op == OTA_OP_CFG_PUT && st->phase == OTA_STEP_PHASE_POST_CONFIRM))) {
        n = snprintf(dst, cap, "ota/stage/deltas/%u.btgd", (unsigned)step_idx);
    } else if (st->op == OTA_OP_FILE_PUT || st->op == OTA_OP_FILE_DELTA ||
               st->op == OTA_OP_PEX_INSTALL ||
               (st->op == OTA_OP_CFG_PUT && st->phase == OTA_STEP_PHASE_POST_CONFIRM)) {
        n = snprintf(dst, cap, "ota/stage/%u.bin", (unsigned)step_idx);
    } else {
        dst[0] = '\0';
        return false;
    }
    return n > 0 && (size_t)n < cap;
}

bool ota_pkg_pex_base_path(const ota_pkg_manifest_t *m, const ota_pkg_step_t *st,
                           const char *local_pex_arch, char *dst, size_t cap) {
    if (!st || !dst || cap == 0) return false;
    int n = -1;
    if (st->base_path[0]) {
        n = snprintf(dst, cap, "%s", st->base_path);
    } else {
        const char *arch = (m && m->target_pex_arch[0])
                               ? m->target_pex_arch
                               : ((local_pex_arch && local_pex_arch[0]) ? local_pex_arch : NULL);
        if (arch) {
            n = snprintf(dst, cap, "pex/%s.%s.pex", st->name, arch);
        } else {
            n = snprintf(dst, cap, "pex/%s.pex", st->name);
        }
    }
    return n > 0 && (size_t)n < cap;
}

/* ---------- Zero-heap recursive-descent JSON parser ---------- */

typedef struct {
    const char *p;
    const char *end;
    int         depth;
} jp_t;

static void jp_ws(jp_t *j) {
    while (j->p < j->end) {
        char c = *j->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') j->p++;
        else break;
    }
}

static bool jp_eat(jp_t *j, char ch) {
    jp_ws(j);
    if (j->p < j->end && *j->p == ch) {
        j->p++;
        return true;
    }
    return false;
}

static bool jp_str(jp_t *j, char *out, size_t cap) {
    jp_ws(j);
    if (j->p >= j->end || *j->p != '"') return false;
    j->p++;
    size_t w = 0;
    while (j->p < j->end) {
        char c = *j->p++;
        if (c == '"') {
            if (out && cap > 0) out[w] = '\0';
            return true;
        }
        if (c == '\\') {
            if (j->p >= j->end) return false;
            char e = *j->p++;
            switch (e) {
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            case 'b':  c = '\b'; break;
            case 'f':  c = '\f'; break;
            case 'n':  c = '\n'; break;
            case 'r':  c = '\r'; break;
            case 't':  c = '\t'; break;
            default:   c = e;    break;
            }
        }
        if (out && cap > 0) {
            if (w + 1u >= cap) return false;
            out[w++] = c;
        }
    }
    return false;
}

static bool jp_bool(jp_t *j, bool *out) {
    jp_ws(j);
    if ((size_t)(j->end - j->p) >= 4u && memcmp(j->p, "true", 4) == 0) {
        j->p += 4;
        *out = true;
        return true;
    }
    if ((size_t)(j->end - j->p) >= 5u && memcmp(j->p, "false", 5) == 0) {
        j->p += 5;
        *out = false;
        return true;
    }
    return false;
}

static bool jp_u32(jp_t *j, uint32_t *out) {
    jp_ws(j);
    if (j->p >= j->end || *j->p < '0' || *j->p > '9') return false;
    uint64_t v = 0;
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
        v = v * 10u + (uint64_t)(*j->p - '0');
        if (v > UINT32_MAX) return false;
        j->p++;
    }
    *out = (uint32_t)v;
    return true;
}

static bool jp_skip(jp_t *j);

static bool jp_skip_obj(jp_t *j) {
    if (++j->depth > 16) return false;
    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) { j->depth--; return true; }
    for (;;) {
        if (!jp_str(j, NULL, 0)) return false;
        if (!jp_eat(j, ':')) return false;
        if (!jp_skip(j)) return false;
        if (jp_eat(j, ',')) continue;
        if (jp_eat(j, '}')) { j->depth--; return true; }
        return false;
    }
}

static bool jp_skip_arr(jp_t *j) {
    if (++j->depth > 16) return false;
    if (!jp_eat(j, '[')) return false;
    if (jp_eat(j, ']')) { j->depth--; return true; }
    for (;;) {
        if (!jp_skip(j)) return false;
        if (jp_eat(j, ',')) continue;
        if (jp_eat(j, ']')) { j->depth--; return true; }
        return false;
    }
}

static bool jp_skip(jp_t *j) {
    jp_ws(j);
    if (j->p >= j->end) return false;
    char c = *j->p;
    if (c == '"') return jp_str(j, NULL, 0);
    if (c == '{') return jp_skip_obj(j);
    if (c == '[') return jp_skip_arr(j);
    if (c == 't' && (size_t)(j->end - j->p) >= 4u && memcmp(j->p, "true", 4) == 0) {
        j->p += 4;
        return true;
    }
    if (c == 'f' && (size_t)(j->end - j->p) >= 5u && memcmp(j->p, "false", 5) == 0) {
        j->p += 5;
        return true;
    }
    if (c == 'n' && (size_t)(j->end - j->p) >= 4u && memcmp(j->p, "null", 4) == 0) {
        j->p += 4;
        return true;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        if (*j->p == '-') j->p++;
        if (j->p >= j->end || *j->p < '0' || *j->p > '9') return false;
        while (j->p < j->end && (*j->p >= '0' && *j->p <= '9')) j->p++;
        if (j->p < j->end && *j->p == '.') {
            j->p++;
            while (j->p < j->end && (*j->p >= '0' && *j->p <= '9')) j->p++;
        }
        if (j->p < j->end && (*j->p == 'e' || *j->p == 'E')) {
            j->p++;
            if (j->p < j->end && (*j->p == '+' || *j->p == '-')) j->p++;
            while (j->p < j->end && (*j->p >= '0' && *j->p <= '9')) j->p++;
        }
        return true;
    }
    return false;
}

static bool jp_hex32(jp_t *j, uint8_t out[32], bool *has_out) {
    char buf[72];
    if (!jp_str(j, buf, sizeof buf)) return false;
    if (buf[0] == '\0') {
        *has_out = false;
        return true;
    }
    if (!ota_hex_decode(buf, out, 32)) return false;
    *has_out = true;
    return true;
}

static bool parse_target_obj(jp_t *j, ota_pkg_manifest_t *m) {
    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) return true;
    for (;;) {
        char key[32];
        if (!jp_str(j, key, sizeof key) || !jp_eat(j, ':')) return false;
        if (strcmp(key, "board") == 0) {
            if (!jp_str(j, m->target_board, sizeof m->target_board)) return false;
        } else if (strcmp(key, "arch") == 0) {
            if (!jp_str(j, m->target_arch, sizeof m->target_arch)) return false;
        } else if (strcmp(key, "pex_arch") == 0) {
            if (!jp_str(j, m->target_pex_arch, sizeof m->target_pex_arch)) return false;
        } else if (strcmp(key, "min_fw_version") == 0) {
            if (!jp_str(j, m->target_min_fw_version, sizeof m->target_min_fw_version)) return false;
        } else if (strcmp(key, "base_fw_sha256") == 0) {
            if (!jp_hex32(j, m->target_base_fw_sha256, &m->has_target_base_fw_sha256)) return false;
        } else {
            if (!jp_skip(j)) return false;
        }
        if (jp_eat(j, ',')) continue;
        return jp_eat(j, '}');
    }
}

static bool parse_staging_obj(jp_t *j, ota_pkg_manifest_t *m) {
    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) return true;
    for (;;) {
        char key[32];
        if (!jp_str(j, key, sizeof key) || !jp_eat(j, ':')) return false;
        if (strcmp(key, "prefer") == 0) {
            if (!jp_str(j, m->staging_prefer, sizeof m->staging_prefer)) return false;
        } else if (strcmp(key, "allow_streaming") == 0) {
            if (!jp_bool(j, &m->staging_allow_streaming)) return false;
        } else if (strcmp(key, "min_lfs_free_bytes") == 0) {
            if (!jp_u32(j, &m->staging_min_lfs_free_bytes)) return false;
        } else if (strcmp(key, "min_sd_free_bytes") == 0) {
            if (!jp_u32(j, &m->staging_min_sd_free_bytes)) return false;
        } else {
            if (!jp_skip(j)) return false;
        }
        if (jp_eat(j, ',')) continue;
        return jp_eat(j, '}');
    }
}

static bool parse_chain_obj(jp_t *j, ota_pkg_manifest_t *m) {
    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) return true;
    for (;;) {
        char key[32];
        if (!jp_str(j, key, sizeof key) || !jp_eat(j, ':')) return false;
        if (strcmp(key, "index") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v > 255u) return false;
            m->chain_index = (uint8_t)v;
        } else if (strcmp(key, "total") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v > 255u) return false;
            m->chain_total = (uint8_t)v;
        } else if (strcmp(key, "requires_pkg_id") == 0) {
            if (!jp_str(j, m->chain_requires_pkg_id, sizeof m->chain_requires_pkg_id)) return false;
        } else {
            if (!jp_skip(j)) return false;
        }
        if (jp_eat(j, ',')) continue;
        return jp_eat(j, '}');
    }
}

static bool parse_gate_obj(jp_t *j, ota_tbyb_gate_t *g) {
    memset(g, 0, sizeof *g);
    g->count = 2u;
    g->interval_ms = 2000u;
    g->expect_status = 200u;
    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) return false;
    for (;;) {
        char key[32];
        if (!jp_str(j, key, sizeof key) || !jp_eat(j, ':')) return false;
        if (strcmp(key, "type") == 0) {
            char tv[24];
            if (!jp_str(j, tv, sizeof tv)) return false;
            if (strcmp(tv, "uplink") == 0)           g->type = OTA_GATE_UPLINK;
            else if (strcmp(tv, "icmp_ping") == 0)   g->type = OTA_GATE_ICMP_PING;
            else if (strcmp(tv, "tcp_connect") == 0) g->type = OTA_GATE_TCP_CONNECT;
            else if (strcmp(tv, "http_probe") == 0)  g->type = OTA_GATE_HTTP_PROBE;
            else if (strcmp(tv, "ble_ready") == 0)   g->type = OTA_GATE_BLE_READY;
            else if (strcmp(tv, "c6_ready") == 0)    g->type = OTA_GATE_C6_READY;
            else if (strcmp(tv, "pipe_client") == 0) g->type = OTA_GATE_PIPE_CLIENT;
            else return false;
        } else if (strcmp(key, "interface") == 0) {
            if (!jp_str(j, g->interface_name, sizeof g->interface_name)) return false;
        } else if (strcmp(key, "host") == 0 || strcmp(key, "url") == 0) {
            if (!jp_str(j, g->host, sizeof g->host)) return false;
        } else if (strcmp(key, "transport") == 0) {
            if (!jp_str(j, g->transport, sizeof g->transport)) return false;
        } else if (strcmp(key, "port") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v > 65535u) return false;
            g->port = (uint16_t)v;
        } else if (strcmp(key, "expect_status") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v > 999u) return false;
            g->expect_status = (uint16_t)v;
        } else if (strcmp(key, "count") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v == 0 || v > 65535u) return false;
            g->count = (uint16_t)v;
        } else if (strcmp(key, "interval_ms") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v > 65535u) return false;
            g->interval_ms = (uint16_t)v;
        } else if (strcmp(key, "timeout_s") == 0) {
            uint32_t v = 0;
            if (!jp_u32(j, &v) || v > 65535u) return false;
            g->timeout_s = (uint16_t)v;
        } else {
            if (!jp_skip(j)) return false;
        }
        if (jp_eat(j, ',')) continue;
        if (!jp_eat(j, '}')) return false;
        return g->type != OTA_GATE_NONE;
    }
}

static bool parse_tbyb_obj(jp_t *j, ota_tbyb_cfg_t *t) {
    t->present = true;
    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) return true;
    for (;;) {
        char key[32];
        if (!jp_str(j, key, sizeof key) || !jp_eat(j, ':')) return false;
        if (strcmp(key, "mode") == 0) {
            char mv[16];
            if (!jp_str(j, mv, sizeof mv)) return false;
            if (strcmp(mv, "auto") == 0)        t->mode = OTA_TBYB_AUTO;
            else if (strcmp(mv, "manual") == 0) t->mode = OTA_TBYB_MANUAL;
            else if (strcmp(mv, "hybrid") == 0) t->mode = OTA_TBYB_HYBRID;
            else return false;
        } else if (strcmp(key, "timeout_s") == 0) {
            if (!jp_u32(j, &t->timeout_s)) return false;
        } else if (strcmp(key, "min_uptime_s") == 0) {
            if (!jp_u32(j, &t->min_uptime_s)) return false;
        } else if (strcmp(key, "revert_configs_on_fail") == 0) {
            if (!jp_bool(j, &t->revert_configs_on_fail)) return false;
        } else if (strcmp(key, "require_gates_for_manual") == 0) {
            if (!jp_bool(j, &t->require_gates_for_manual)) return false;
        } else if (strcmp(key, "gates") == 0) {
            if (!jp_eat(j, '[')) return false;
            if (!jp_eat(j, ']')) {
                for (;;) {
                    if (t->gate_count >= OTA_PKG_MAX_GATES) return false;
                    if (!parse_gate_obj(j, &t->gates[t->gate_count])) return false;
                    t->gate_count++;
                    if (jp_eat(j, ',')) continue;
                    if (!jp_eat(j, ']')) return false;
                    break;
                }
            }
        } else if (strcmp(key, "manual_channels") == 0) {
            if (!jp_eat(j, '[')) return false;
            if (!jp_eat(j, ']')) {
                for (;;) {
                    if (t->manual_channel_count >= OTA_PKG_MAX_CHANNELS) return false;
                    if (!jp_str(j, t->manual_channels[t->manual_channel_count],
                                sizeof t->manual_channels[0])) return false;
                    t->manual_channel_count++;
                    if (jp_eat(j, ',')) continue;
                    if (!jp_eat(j, ']')) return false;
                    break;
                }
            }
        } else {
            if (!jp_skip(j)) return false;
        }
        if (jp_eat(j, ',')) continue;
        return jp_eat(j, '}');
    }
}

static bool step_needs_member(ota_step_op_t op) {
    return op == OTA_OP_CFG_PUT || op == OTA_OP_FILE_PUT || op == OTA_OP_FILE_DELTA ||
           op == OTA_OP_PEX_INSTALL || op == OTA_OP_COPROC_FLASH || op == OTA_OP_FW_FLASH;
}

static bool parse_step_obj(jp_t *j, ota_pkg_step_t *st, char *err_buf, size_t err_cap) {
    memset(st, 0, sizeof *st);
    st->backup = true;
    st->arm = true;
    st->reboot = true;
    st->encoding = OTA_ENC_RAW;
    bool has_phase = false;

    if (!jp_eat(j, '{')) return false;
    if (jp_eat(j, '}')) return false;
    for (;;) {
        char key[32];
        if (!jp_str(j, key, sizeof key) || !jp_eat(j, ':')) return false;
        if (strcmp(key, "id") == 0) {
            if (!jp_str(j, st->id, sizeof st->id)) return false;
        } else if (strcmp(key, "phase") == 0) {
            char pv[24];
            if (!jp_str(j, pv, sizeof pv)) return false;
            if (strcmp(pv, "pre_reboot") == 0)        st->phase = OTA_STEP_PHASE_PRE_REBOOT;
            else if (strcmp(pv, "flash_slot") == 0)   st->phase = OTA_STEP_PHASE_FLASH_SLOT;
            else if (strcmp(pv, "pre_confirm") == 0)  st->phase = OTA_STEP_PHASE_PRE_CONFIRM;
            else if (strcmp(pv, "post_confirm") == 0) st->phase = OTA_STEP_PHASE_POST_CONFIRM;
            else {
                if (err_buf) snprintf(err_buf, err_cap, "invalid step phase");
                return false;
            }
            has_phase = true;
        } else if (strcmp(key, "target") == 0) {
            char tv[24];
            if (!jp_str(j, tv, sizeof tv)) return false;
            if (strcmp(tv, "esp32c6") == 0)       st->coproc_target = OTA_COPROC_ESP32C6;
            else if (strcmp(tv, "cyw43439") == 0) st->coproc_target = OTA_COPROC_CYW43439;
            else {
                if (err_buf) snprintf(err_buf, err_cap, "invalid coproc target");
                return false;
            }
        } else if (strcmp(key, "op") == 0) {
            char ov[24];
            if (!jp_str(j, ov, sizeof ov)) return false;
            if (strcmp(ov, "cfg_put") == 0)            st->op = OTA_OP_CFG_PUT;
            else if (strcmp(ov, "file_put") == 0)      st->op = OTA_OP_FILE_PUT;
            else if (strcmp(ov, "file_delta") == 0)    st->op = OTA_OP_FILE_DELTA;
            else if (strcmp(ov, "file_delete") == 0)   st->op = OTA_OP_FILE_DELETE;
            else if (strcmp(ov, "pex_install") == 0)   st->op = OTA_OP_PEX_INSTALL;
            else if (strcmp(ov, "pex_uninstall") == 0) st->op = OTA_OP_PEX_UNINSTALL;
            else if (strcmp(ov, "coproc_flash") == 0)  st->op = OTA_OP_COPROC_FLASH;
            else if (strcmp(ov, "fw_flash") == 0)      st->op = OTA_OP_FW_FLASH;
            else {
                if (err_buf) snprintf(err_buf, err_cap, "invalid step op");
                return false;
            }
        } else if (strcmp(key, "encoding") == 0) {
            char ev[16];
            if (!jp_str(j, ev, sizeof ev)) return false;
            if (strcmp(ev, "raw") == 0)       st->encoding = OTA_ENC_RAW;
            else if (strcmp(ev, "btgd") == 0) st->encoding = OTA_ENC_BTGD;
            else if (strcmp(ev, "zlib") == 0) st->encoding = OTA_ENC_ZLIB;
            else return false;
        } else if (strcmp(key, "file") == 0) {
            if (!jp_str(j, st->file, sizeof st->file)) return false;
        } else if (strcmp(key, "dst") == 0) {
            if (!jp_str(j, st->dst, sizeof st->dst)) return false;
        } else if (strcmp(key, "base_path") == 0) {
            if (!jp_str(j, st->base_path, sizeof st->base_path)) return false;
        } else if (strcmp(key, "name") == 0) {
            if (!jp_str(j, st->name, sizeof st->name)) return false;
        } else if (strcmp(key, "size") == 0) {
            if (!jp_u32(j, &st->size)) return false;
        } else if (strcmp(key, "uncomp_size") == 0) {
            if (!jp_u32(j, &st->uncomp_size)) return false;
        } else if (strcmp(key, "target_size") == 0) {
            if (!jp_u32(j, &st->target_size)) return false;
        } else if (strcmp(key, "sha256") == 0) {
            if (!jp_hex32(j, st->sha256, &st->has_sha256)) return false;
        } else if (strcmp(key, "base_sha256") == 0) {
            if (!jp_hex32(j, st->base_sha256, &st->has_base_sha256)) return false;
        } else if (strcmp(key, "target_sha256") == 0) {
            if (!jp_hex32(j, st->target_sha256, &st->has_target_sha256)) return false;
        } else if (strcmp(key, "backup") == 0) {
            if (!jp_bool(j, &st->backup)) return false;
        } else if (strcmp(key, "optional") == 0) {
            if (!jp_bool(j, &st->optional)) return false;
        } else if (strcmp(key, "start_after") == 0) {
            if (!jp_bool(j, &st->start_after)) return false;
        } else if (strcmp(key, "autostart") == 0) {
            if (!jp_bool(j, &st->autostart)) return false;
        } else if (strcmp(key, "arm") == 0) {
            if (!jp_bool(j, &st->arm)) return false;
        } else if (strcmp(key, "reboot") == 0) {
            if (!jp_bool(j, &st->reboot)) return false;
        } else {
            if (!jp_skip(j)) return false;
        }
        if (jp_eat(j, ',')) continue;
        if (!jp_eat(j, '}')) return false;
        break;
    }

    if (st->op == OTA_OP_NONE) {
        if (err_buf) snprintf(err_buf, err_cap, "step missing op");
        return false;
    }
    if (!has_phase) {
        if (st->op == OTA_OP_FW_FLASH) st->phase = OTA_STEP_PHASE_FLASH_SLOT;
        else if (st->op == OTA_OP_CFG_PUT) st->phase = OTA_STEP_PHASE_PRE_REBOOT;
        else if (st->op == OTA_OP_COPROC_FLASH) st->phase = OTA_STEP_PHASE_PRE_CONFIRM;
        else st->phase = OTA_STEP_PHASE_POST_CONFIRM;
    }

    /* Validate allowed phase per op (Spec Section 4.2) */
    switch (st->op) {
    case OTA_OP_CFG_PUT:
    case OTA_OP_FILE_PUT:
        if (st->phase != OTA_STEP_PHASE_PRE_REBOOT &&
            st->phase != OTA_STEP_PHASE_POST_CONFIRM) return false;
        break;
    case OTA_OP_FILE_DELTA:
    case OTA_OP_FILE_DELETE:
    case OTA_OP_PEX_INSTALL:
    case OTA_OP_PEX_UNINSTALL:
        if (st->phase != OTA_STEP_PHASE_POST_CONFIRM) return false;
        break;
    case OTA_OP_COPROC_FLASH:
        if (st->phase != OTA_STEP_PHASE_PRE_CONFIRM &&
            st->phase != OTA_STEP_PHASE_POST_CONFIRM) return false;
        break;
    case OTA_OP_FW_FLASH:
        if (st->phase != OTA_STEP_PHASE_FLASH_SLOT) return false;
        break;
    default:
        return false;
    }

    if (step_needs_member(st->op)) {
        if (!valid_rel_path(st->file) || !st->has_sha256) {
            if (err_buf) snprintf(err_buf, err_cap, "step missing file or sha256");
            return false;
        }
    }
    if (st->op == OTA_OP_CFG_PUT) {
        if (!valid_rel_path(st->dst) || strncmp(st->dst, "cfg/", 4) != 0) {
            if (err_buf) snprintf(err_buf, err_cap, "cfg_put dst must be under cfg/");
            return false;
        }
    } else if (st->op == OTA_OP_FILE_PUT || st->op == OTA_OP_FILE_DELTA ||
               st->op == OTA_OP_FILE_DELETE) {
        if (!valid_rel_path(st->dst)) {
            if (err_buf) snprintf(err_buf, err_cap, "invalid step dst path");
            return false;
        }
    } else if (st->op == OTA_OP_PEX_INSTALL || st->op == OTA_OP_PEX_UNINSTALL) {
        if (!st->name[0]) {
            if (err_buf) snprintf(err_buf, err_cap, "pex step missing name");
            return false;
        }
        if (st->base_path[0]) {
            const char *bp = st->base_path;
            if (strncmp(bp, "sd:/", 4) == 0) bp += 4;
            if (!valid_rel_path(bp)) {
                if (err_buf) snprintf(err_buf, err_cap, "invalid pex base_path");
                return false;
            }
        }
    }
    return true;
}

int ota_pkg_parse_manifest(const char *json, size_t len, ota_pkg_manifest_t *out,
                           char *err_buf, size_t err_cap) {
    if (!json || len == 0 || len > OTA_PKG_MANIFEST_MAX || !out) {
        if (err_buf) snprintf(err_buf, err_cap, "invalid manifest arg");
        return OTA_PKG_ERR_MANIFEST;
    }
    memset(out, 0, sizeof *out);
    snprintf(out->staging_prefer, sizeof out->staging_prefer, "sd");
    out->staging_allow_streaming = true;
    out->chain_index = 1u;
    out->chain_total = 1u;
    out->tbyb.mode = OTA_TBYB_AUTO;
    out->tbyb.timeout_s = 180u;
    out->tbyb.min_uptime_s = 10u;
    out->tbyb.revert_configs_on_fail = true;
    out->tbyb.require_gates_for_manual = true;
    out->fw_step_idx = -1;

    jp_t j = { .p = json, .end = json + len, .depth = 0 };
    if (!jp_eat(&j, '{')) {
        if (err_buf) snprintf(err_buf, err_cap, "manifest not JSON object");
        return OTA_PKG_ERR_MANIFEST;
    }
    if (!jp_eat(&j, '}')) {
        for (;;) {
            char key[32];
            if (!jp_str(&j, key, sizeof key) || !jp_eat(&j, ':')) {
                if (err_buf) snprintf(err_buf, err_cap, "manifest syntax error");
                return OTA_PKG_ERR_MANIFEST;
            }
            if (strcmp(key, "schema") == 0) {
                if (!jp_str(&j, out->schema, sizeof out->schema)) return OTA_PKG_ERR_MANIFEST;
            } else if (strcmp(key, "pkg_id") == 0) {
                if (!jp_str(&j, out->pkg_id, sizeof out->pkg_id)) return OTA_PKG_ERR_MANIFEST;
            } else if (strcmp(key, "version") == 0) {
                if (!jp_str(&j, out->version, sizeof out->version)) return OTA_PKG_ERR_MANIFEST;
            } else if (strcmp(key, "created_utc") == 0) {
                if (!jp_str(&j, out->created_utc, sizeof out->created_utc)) return OTA_PKG_ERR_MANIFEST;
            } else if (strcmp(key, "target") == 0) {
                if (!parse_target_obj(&j, out)) {
                    if (err_buf) snprintf(err_buf, err_cap, "bad target object");
                    return OTA_PKG_ERR_MANIFEST;
                }
            } else if (strcmp(key, "staging") == 0) {
                if (!parse_staging_obj(&j, out)) {
                    if (err_buf) snprintf(err_buf, err_cap, "bad staging object");
                    return OTA_PKG_ERR_MANIFEST;
                }
            } else if (strcmp(key, "stage_chain") == 0) {
                if (!parse_chain_obj(&j, out)) {
                    if (err_buf) snprintf(err_buf, err_cap, "bad stage_chain object");
                    return OTA_PKG_ERR_MANIFEST;
                }
            } else if (strcmp(key, "tbyb") == 0) {
                if (!parse_tbyb_obj(&j, &out->tbyb)) {
                    if (err_buf) snprintf(err_buf, err_cap, "bad tbyb object");
                    return OTA_PKG_ERR_MANIFEST;
                }
            } else if (strcmp(key, "steps") == 0) {
                if (!jp_eat(&j, '[')) return OTA_PKG_ERR_MANIFEST;
                if (!jp_eat(&j, ']')) {
                    for (;;) {
                        if (out->step_count >= OTA_PKG_MAX_STEPS) {
                            if (err_buf) snprintf(err_buf, err_cap, "too many steps");
                            return OTA_PKG_ERR_MANIFEST;
                        }
                        ota_pkg_step_t *st = &out->steps[out->step_count];
                        if (!parse_step_obj(&j, st, err_buf, err_cap)) {
                            return OTA_PKG_ERR_MANIFEST;
                        }
                        if (st->op == OTA_OP_FW_FLASH) {
                            if (out->has_fw_flash) {
                                if (err_buf) snprintf(err_buf, err_cap, "duplicate fw_flash");
                                return OTA_PKG_ERR_MANIFEST;
                            }
                            out->has_fw_flash = true;
                            out->fw_step_idx = (int8_t)out->step_count;
                        } else if (st->op == OTA_OP_COPROC_FLASH) {
                            out->has_coproc_flash = true;
                        }
                        out->step_count++;
                        if (jp_eat(&j, ',')) continue;
                        if (!jp_eat(&j, ']')) return OTA_PKG_ERR_MANIFEST;
                        break;
                    }
                }
            } else {
                if (!jp_skip(&j)) return OTA_PKG_ERR_MANIFEST;
            }
            if (jp_eat(&j, ',')) continue;
            if (!jp_eat(&j, '}')) {
                if (err_buf) snprintf(err_buf, err_cap, "unterminated manifest");
                return OTA_PKG_ERR_MANIFEST;
            }
            break;
        }
    }

    if (strcmp(out->schema, "btgw.ota.v1") != 0) {
        if (err_buf) snprintf(err_buf, err_cap, "unsupported schema");
        return OTA_PKG_ERR_MANIFEST;
    }
    if (!valid_pkg_id(out->pkg_id)) {
        if (err_buf) snprintf(err_buf, err_cap, "invalid pkg_id");
        return OTA_PKG_ERR_MANIFEST;
    }
    if (!out->version[0]) {
        if (err_buf) snprintf(err_buf, err_cap, "missing version");
        return OTA_PKG_ERR_MANIFEST;
    }
    if (out->step_count == 0) {
        if (err_buf) snprintf(err_buf, err_cap, "manifest has no steps");
        return OTA_PKG_ERR_MANIFEST;
    }
    return OTA_PKG_OK;
}

/* ---------- Internal FS / event helpers ---------- */

static void set_err(ota_pkg_t *p, int code, const char *msg) {
    if (p->err_code == OTA_PKG_OK) {
        p->err_code = code;
        snprintf(p->err_msg, sizeof p->err_msg, "%s", msg ? msg : "ota error");
    }
    p->phase = OTA_PHASE_ERROR;
    fs_untar_set_err(&p->untar, p->err_msg);
}

static void emit_state_ev(ota_pkg_t *p) {
    if (!p->io.on_event) return;
    char buf[256];
    snprintf(buf, sizeof buf,
             "{\"ev\":\"ota.state\",\"pkg_id\":\"%s\",\"phase\":\"%s\",\"mode\":\"%s\"}",
             p->manifest.pkg_id,
             ota_phase_name(p->phase),
             p->opts.mode == OTA_PKG_MODE_SD ? "sd" : "stream");
    p->io.on_event(p->io.ctx, "ota.state", buf);
}

static void emit_verify_ev(ota_pkg_t *p, int8_t step_idx, const char *step_id,
                           const char *step_op, const char *dst,
                           uint32_t done, uint32_t total) {
    if (!p->io.on_event) return;
    uint32_t pct = (total > 0) ? (uint32_t)(((uint64_t)done * 100ULL) / total) : 100u;
    if (pct > 100u) pct = 100u;
    char buf[384];
    snprintf(buf, sizeof buf,
             "{\"ev\":\"ota.progress\",\"pkg_id\":\"%s\",\"mode\":\"%s\",\"phase\":\"verifying\","
             "\"step\":%d,\"step_count\":%u,\"step_id\":\"%s\",\"step_op\":\"%s\","
             "\"dst\":\"%s\",\"bytes_done\":%lu,\"bytes_total\":%lu,\"pct\":%u}",
             p->manifest.pkg_id,
             p->opts.mode == OTA_PKG_MODE_SD ? "sd" : "stream",
             (int)(step_idx >= 0 ? step_idx : 0),
             (unsigned)p->manifest.step_count,
             step_id ? step_id : "",
             step_op ? step_op : "",
             dst ? dst : "",
             (unsigned long)done,
             (unsigned long)total,
             (unsigned)pct);
    p->io.on_event(p->io.ctx, "ota.progress", buf);
}

static void record_fail_target(ota_pkg_t *p, const char *step_id, const char *dst) {
    if (step_id && step_id[0]) {
        snprintf(p->fail_step_id, sizeof p->fail_step_id, "%s", step_id);
    }
    if (dst && dst[0]) {
        snprintf(p->fail_dst, sizeof p->fail_dst, "%s", dst);
    }
}

static void emit_progress_ev(ota_pkg_t *p, int8_t step_idx, uint32_t done, uint32_t total) {
    if (!p->io.on_event) return;
    const ota_pkg_step_t *st = (step_idx >= 0 && (uint8_t)step_idx < p->manifest.step_count)
                                   ? &p->manifest.steps[step_idx]
                                   : NULL;
    uint32_t pct = (total > 0) ? (uint32_t)(((uint64_t)done * 100ULL) / total) : 100u;
    if (pct > 100u) pct = 100u;
    char buf[320];
    snprintf(buf, sizeof buf,
             "{\"ev\":\"ota.progress\",\"pkg_id\":\"%s\",\"mode\":\"%s\",\"phase\":\"%s\","
             "\"step\":%d,\"step_count\":%u,\"step_id\":\"%s\",\"step_op\":\"%s\","
             "\"bytes_done\":%lu,\"bytes_total\":%lu,\"pct\":%u}",
             p->manifest.pkg_id,
             p->opts.mode == OTA_PKG_MODE_SD ? "sd" : "stream",
             ota_phase_name(p->phase),
             (int)(step_idx >= 0 ? step_idx : 0),
             (unsigned)p->manifest.step_count,
             st ? st->id : "",
             st ? ota_step_op_name(st->op) : "",
             (unsigned long)done,
             (unsigned long)total,
             (unsigned)pct);
    p->io.on_event(p->io.ctx, "ota.progress", buf);
}

static void ensure_parents(const ota_pkg_io_t *io, const char *path) {
    if (!io->fs_mkdir || !path) return;
    char dir[OTA_PKG_PATH_MAX + 8];
    size_t n = strlen(path);
    if (n >= sizeof dir) return;
    memcpy(dir, path, n + 1);
    for (char *c = dir; *c; c++) {
        if (*c == '/') {
            *c = '\0';
            if (dir[0]) (void)io->fs_mkdir(io->ctx, dir);
            *c = '/';
        }
    }
}

static int write_atomic_buf(const ota_pkg_io_t *io, const char *dst,
                            const uint8_t *data, size_t len) {
    if (!io->fs_open_write || !io->fs_write || !io->fs_close || !io->fs_replace) {
        return OTA_PKG_ERR_IO;
    }
    char tmp[OTA_PKG_PATH_MAX + 8];
    int n = snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    if (n <= 0 || (size_t)n >= sizeof tmp) return OTA_PKG_ERR_IO;
    ensure_parents(io, dst);
    void *h = io->fs_open_write(io->ctx, tmp);
    if (!h) return OTA_PKG_ERR_IO;
    if (len > 0 && io->fs_write(io->ctx, h, data, len) < 0) {
        (void)io->fs_close(io->ctx, h, true);
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    if (io->fs_close(io->ctx, h, false) < 0) {
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    if (io->fs_replace(io->ctx, tmp, dst) < 0) {
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    return OTA_PKG_OK;
}

static int copy_lfs_file(const ota_pkg_io_t *io, const char *src, const char *dst) {
    if (!io->fs_open_read || !io->fs_read || !io->fs_open_write ||
        !io->fs_write || !io->fs_close || !io->fs_replace) {
        return OTA_PKG_ERR_IO;
    }
    size_t sz = 0;
    void *rh = io->fs_open_read(io->ctx, src, &sz);
    if (!rh) return OTA_PKG_ERR_IO;

    char tmp[OTA_PKG_PATH_MAX + 8];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    if (tn <= 0 || (size_t)tn >= sizeof tmp) {
        (void)io->fs_close(io->ctx, rh, false);
        return OTA_PKG_ERR_IO;
    }
    ensure_parents(io, dst);
    void *wh = io->fs_open_write(io->ctx, tmp);
    if (!wh) {
        (void)io->fs_close(io->ctx, rh, false);
        return OTA_PKG_ERR_IO;
    }
    uint8_t buf[512];
    int rc = OTA_PKG_OK;
    for (;;) {
        int r = io->fs_read(io->ctx, rh, buf, sizeof buf);
        if (r < 0) { rc = OTA_PKG_ERR_IO; break; }
        if (r == 0) break;
        if (io->fs_write(io->ctx, wh, buf, (size_t)r) < 0) { rc = OTA_PKG_ERR_IO; break; }
    }
    (void)io->fs_close(io->ctx, rh, false);
    if (rc != OTA_PKG_OK) {
        (void)io->fs_close(io->ctx, wh, true);
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return rc;
    }
    if (io->fs_close(io->ctx, wh, false) < 0) {
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    if (io->fs_replace(io->ctx, tmp, dst) < 0) {
        if (io->fs_remove) (void)io->fs_remove(io->ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    return OTA_PKG_OK;
}

static bool list_contains(char arr[][OTA_PKG_PATH_MAX], uint8_t cnt, const char *path) {
    for (uint8_t i = 0; i < cnt; i++) {
        if (strcmp(arr[i], path) == 0) return true;
    }
    return false;
}

static int backup_cfg_target(ota_pkg_t *p, const char *dst) {
    if (list_contains(p->cfg_backed_up, p->cfg_backed_up_count, dst) ||
        list_contains(p->cfg_created, p->cfg_created_count, dst)) {
        return OTA_PKG_OK;
    }
    size_t sz = 0;
    bool exists = (p->io.fs_stat && p->io.fs_stat(p->io.ctx, dst, &sz) == 0);
    if (exists) {
        if (p->cfg_backed_up_count >= OTA_PKG_MAX_CFGS) return OTA_PKG_ERR_IO;
        char bak[OTA_PKG_PATH_MAX + 12];
        int n = snprintf(bak, sizeof bak, "ota/bak/%s", dst);
        if (n <= 0 || (size_t)n >= sizeof bak) return OTA_PKG_ERR_IO;
        if (copy_lfs_file(&p->io, dst, bak) != OTA_PKG_OK) return OTA_PKG_ERR_IO;
        snprintf(p->cfg_backed_up[p->cfg_backed_up_count++], OTA_PKG_PATH_MAX, "%s", dst);
    } else {
        if (p->cfg_created_count >= OTA_PKG_MAX_CFGS) return OTA_PKG_ERR_IO;
        snprintf(p->cfg_created[p->cfg_created_count++], OTA_PKG_PATH_MAX, "%s", dst);
    }
    return OTA_PKG_OK;
}

static void track_staged_file(ota_pkg_t *p, const char *path) {
    if (!path || !path[0]) return;
    if (p->staged_file_count >= OTA_PKG_MAX_STEPS) return;
    for (uint8_t i = 0; i < p->staged_file_count; i++) {
        if (strcmp(p->staged_files[i], path) == 0) return;
    }
    snprintf(p->staged_files[p->staged_file_count++], OTA_PKG_PATH_MAX, "%s", path);
}

/* ---------- Signature & Preflight gates ---------- */

static bool unsigned_policy_enabled(const ota_pkg_t *p) {
#if CONFIG_PEX_ALLOW_UNSIGNED
    return p->opts.allow_unsigned && p->opts.dev_unsigned_enabled;
#else
    (void)p;
    return false;
#endif
}

static bool verify_manifest_ecdsa(ota_pkg_t *p, const uint8_t hash32[32], const uint8_t sig64[64]) {
    if (p->io.ecdsa_verify) {
        return p->io.ecdsa_verify(p->io.ctx, hash32, sig64);
    }
#if OTA_PKG_HAS_UECC
    return uECC_verify(OTA_PUBKEY, hash32, sig64) == 1;
#else
    (void)hash32;
    (void)sig64;
    return false;
#endif
}

static bool check_last_completed_pkg_id(ota_pkg_t *p, const char *req_id) {
    if (!p->io.fs_open_read || !p->io.fs_read || !p->io.fs_close) return false;
    size_t sz = 0;
    void *h = p->io.fs_open_read(p->io.ctx, "ota/last_completed.json", &sz);
    if (!h) return false;
    char buf[512];
    size_t fill = 0;
    while (fill + 1u < sizeof buf) {
        int r = p->io.fs_read(p->io.ctx, h, (uint8_t *)buf + fill, sizeof(buf) - 1u - fill);
        if (r <= 0) break;
        fill += (size_t)r;
    }
    (void)p->io.fs_close(p->io.ctx, h, false);
    buf[fill] = '\0';

    jp_t j = { .p = buf, .end = buf + fill, .depth = 0 };
    if (!jp_eat(&j, '{')) return false;
    if (jp_eat(&j, '}')) return false;
    for (;;) {
        char key[32];
        if (!jp_str(&j, key, sizeof key) || !jp_eat(&j, ':')) return false;
        if (strcmp(key, "pkg_id") == 0) {
            char got[OTA_PKG_ID_MAX + 1];
            if (!jp_str(&j, got, sizeof got)) return false;
            return strcmp(got, req_id) == 0;
        }
        if (!jp_skip(&j)) return false;
        if (jp_eat(&j, ',')) continue;
        return false;
    }
}

static bool verify_file_sha256_io(ota_pkg_t *p, const char *path,
                                  const uint8_t want_sha256[32],
                                  uint32_t *out_bytes) {
    sha256_ctx_t sc;
    sha256_init(&sc);
    uint8_t buf[512];
    uint32_t total = 0;

    if (strncmp(path, "sd:/", 4) == 0) {
        if (!p->io.sd_read_at) {
            if (out_bytes) *out_bytes = 0;
            return false;
        }
        uint32_t off = 0;
        bool any = false;
        for (;;) {
            int r = p->io.sd_read_at(p->io.ctx, path, off, buf, sizeof buf);
            if (r < 0) {
                if (out_bytes) *out_bytes = total;
                return false;
            }
            if (r == 0) break;
            any = true;
            sha256_update(&sc, buf, (size_t)r);
            off += (uint32_t)r;
            total += (uint32_t)r;
        }
        if (out_bytes) *out_bytes = total;
        if (!any) return false;
    } else {
        if (!p->io.fs_open_read || !p->io.fs_read || !p->io.fs_close) {
            if (out_bytes) *out_bytes = 0;
            return false;
        }
        size_t sz = 0;
        void *h = p->io.fs_open_read(p->io.ctx, path, &sz);
        if (!h) {
            if (out_bytes) *out_bytes = 0;
            return false;
        }
        for (;;) {
            int r = p->io.fs_read(p->io.ctx, h, buf, sizeof buf);
            if (r < 0) {
                (void)p->io.fs_close(p->io.ctx, h, false);
                if (out_bytes) *out_bytes = total;
                return false;
            }
            if (r == 0) break;
            sha256_update(&sc, buf, (size_t)r);
            total += (uint32_t)r;
        }
        (void)p->io.fs_close(p->io.ctx, h, false);
        if (out_bytes) *out_bytes = total;
    }

    uint8_t digest[32];
    sha256_final(&sc, digest);
    return memcmp(digest, want_sha256, 32) == 0;
}

static int verify_all_delta_bases(ota_pkg_t *p) {
    const ota_pkg_manifest_t *m = &p->manifest;
    for (uint8_t i = 0; i < m->step_count; i++) {
        const ota_pkg_step_t *st = &m->steps[i];
        if (st->encoding != OTA_ENC_BTGD) continue;

        if (st->op == OTA_OP_FW_FLASH) {
            const uint8_t *want = NULL;
            if (m->has_target_base_fw_sha256) want = m->target_base_fw_sha256;
            else if (st->has_base_sha256)     want = st->base_sha256;
            emit_verify_ev(p, (int8_t)i, st->id, "verify_base", "fw/running", 0, 32);
            if (!want || !p->io.running_fw_sha256) {
                record_fail_target(p, st->id, "fw/running");
                set_err(p, OTA_PKG_ERR_BASE_FW, "missing base_fw_sha256");
                return OTA_PKG_ERR_BASE_FW;
            }
            uint8_t cur_sha[32];
            if (p->io.running_fw_sha256(p->io.ctx, cur_sha) != 0 ||
                memcmp(cur_sha, want, 32) != 0) {
                record_fail_target(p, st->id, "fw/running");
                set_err(p, OTA_PKG_ERR_BASE_FW, "base_fw_sha256 mismatch");
                return OTA_PKG_ERR_BASE_FW;
            }
            p->verified_count++;
            emit_verify_ev(p, (int8_t)i, st->id, "verify_base", "fw/running", 32, 32);
        } else if (st->op == OTA_OP_FILE_DELTA || st->op == OTA_OP_CFG_PUT) {
            uint32_t bytes = 0;
            bool ok = st->has_base_sha256 && verify_file_sha256_io(p, st->dst, st->base_sha256, &bytes);
            emit_verify_ev(p, (int8_t)i, st->id, "verify_base", st->dst, bytes, bytes);
            if (!ok) {
                record_fail_target(p, st->id, st->dst);
                set_err(p, OTA_PKG_ERR_BASE_FILE, "delta base file sha256 mismatch");
                return OTA_PKG_ERR_BASE_FILE;
            }
            p->verified_count++;
        } else if (st->op == OTA_OP_PEX_INSTALL) {
            char bp[OTA_PKG_PATH_MAX];
            uint32_t bytes = 0;
            bool path_ok = ota_pkg_pex_base_path(m, st, p->local_pex_arch, bp, sizeof bp);
            bool ok = path_ok && st->has_base_sha256 && verify_file_sha256_io(p, bp, st->base_sha256, &bytes);
            emit_verify_ev(p, (int8_t)i, st->id, "verify_base", path_ok ? bp : st->name, bytes, bytes);
            if (!ok) {
                record_fail_target(p, st->id, path_ok ? bp : st->name);
                set_err(p, OTA_PKG_ERR_BASE_FILE, "pex delta base sha256 mismatch");
                return OTA_PKG_ERR_BASE_FILE;
            }
            p->verified_count++;
        }
    }
    return OTA_PKG_OK;
}

static int run_preflight(ota_pkg_t *p) {
    if (p->preflight_done) return OTA_PKG_OK;
    const ota_pkg_manifest_t *m = &p->manifest;

    if (m->target_board[0] && p->local_board[0] &&
        strcmp(m->target_board, p->local_board) != 0) {
        set_err(p, OTA_PKG_ERR_BOARD, "target.board mismatch");
        return OTA_PKG_ERR_BOARD;
    }
    if (m->target_arch[0] && p->local_arch[0] &&
        strcmp(m->target_arch, p->local_arch) != 0) {
        set_err(p, OTA_PKG_ERR_ARCH, "target.arch mismatch");
        return OTA_PKG_ERR_ARCH;
    }
    if (m->target_pex_arch[0] && p->local_pex_arch[0] &&
        strcmp(m->target_pex_arch, p->local_pex_arch) != 0) {
        set_err(p, OTA_PKG_ERR_ARCH, "target.pex_arch mismatch");
        return OTA_PKG_ERR_ARCH;
    }
    if (p->opts.mode == OTA_PKG_MODE_STREAM && !m->staging_allow_streaming) {
        set_err(p, OTA_PKG_ERR_STAGING, "package requires SD staging");
        return OTA_PKG_ERR_STAGING;
    }
    if (p->opts.mode == OTA_PKG_MODE_STREAM && m->staging_min_lfs_free_bytes > 0) {
        if (!p->io.fs_free_bytes ||
            p->io.fs_free_bytes(p->io.ctx) < m->staging_min_lfs_free_bytes) {
            set_err(p, OTA_PKG_ERR_NOSPC, "insufficient LittleFS free space");
            return OTA_PKG_ERR_NOSPC;
        }
    }
    if (p->opts.mode == OTA_PKG_MODE_SD && m->staging_min_sd_free_bytes > 0) {
        if (p->io.sd_free_bytes &&
            p->io.sd_free_bytes(p->io.ctx) < m->staging_min_sd_free_bytes) {
            set_err(p, OTA_PKG_ERR_NOSPC, "insufficient SD free space");
            return OTA_PKG_ERR_NOSPC;
        }
    }
    if (m->chain_requires_pkg_id[0]) {
        if (!check_last_completed_pkg_id(p, m->chain_requires_pkg_id)) {
            set_err(p, OTA_PKG_ERR_CHAIN, "stage_chain.requires_pkg_id mismatch");
            return OTA_PKG_ERR_CHAIN;
        }
    }

    /* Upfront pre-commit base_sha256 verification for ALL BTGD deltas (fw_flash,
     * every file_delta web asset, and every btgd pex_install) BEFORE touching
     * flash or LittleFS. */
    int brc = verify_all_delta_bases(p);
    if (brc != OTA_PKG_OK) return brc;

    p->preflight_done = true;
    return OTA_PKG_OK;
}

/* ---------- fs_untar callbacks ---------- */

static int find_step_by_file(const ota_pkg_manifest_t *m, const char *path) {
    for (uint8_t i = 0; i < m->step_count; i++) {
        if (m->steps[i].file[0] && strcmp(m->steps[i].file, path) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int on_member_begin(void *ctx, const char *path, uint32_t size) {
    ota_pkg_t *p = (ota_pkg_t *)ctx;
    uint32_t idx = p->member_index++;
    p->cur_kind = MEMBER_NONE;
    p->cur_step_idx = -1;
    p->member_bytes = 0;

    /* Member 0 MUST be manifest.json */
    if (idx == 0) {
        if (strcmp(path, "manifest.json") != 0) {
            set_err(p, OTA_PKG_ERR_MANIFEST, "manifest.json must be first member");
            return OTA_PKG_ERR_MANIFEST;
        }
        if (size == 0 || size > OTA_PKG_MANIFEST_MAX) {
            set_err(p, OTA_PKG_ERR_MANIFEST, "manifest.json invalid size");
            return OTA_PKG_ERR_MANIFEST;
        }
        p->phase = OTA_PHASE_VERIFYING;
        p->cur_kind = MEMBER_MANIFEST;
        p->manifest_len = 0;
        sha256_init(&p->member_sha);
        return 0;
    }

    if (!p->manifest_parsed) {
        set_err(p, OTA_PKG_ERR_MANIFEST, "manifest not parsed");
        return OTA_PKG_ERR_MANIFEST;
    }

    /* Member 1: manifest.sig (required unless dev unsigned policy allows omission) */
    if (idx == 1 && strcmp(path, "manifest.sig") == 0) {
        if (size != OTA_PKG_SIG_LEN) {
            set_err(p, OTA_PKG_ERR_SIG, "manifest.sig must be 64 bytes");
            return OTA_PKG_ERR_SIG;
        }
        p->cur_kind = MEMBER_SIG;
        p->sig_len = 0;
        return 0;
    }

    /* If we reach any non-sig member before sig_verified, check unsigned policy */
    if (!p->sig_verified) {
        if (!unsigned_policy_enabled(p) ||
            p->manifest.has_fw_flash ||
            p->manifest.has_coproc_flash) {
            set_err(p, OTA_PKG_ERR_SIG, "manifest.sig required");
            return OTA_PKG_ERR_SIG;
        }
        p->sig_verified = true;
        int pf = run_preflight(p);
        if (pf != OTA_PKG_OK) return pf;
    }

    if (!p->preflight_done) {
        int pf = run_preflight(p);
        if (pf != OTA_PKG_OK) return pf;
    }

    /* Subsequent members MUST match a declared step in manifest.steps[] */
    int sidx = find_step_by_file(&p->manifest, path);
    if (sidx < 0) {
        set_err(p, OTA_PKG_ERR_UNEXPECTED, "undeclared tar member");
        return OTA_PKG_ERR_UNEXPECTED;
    }
    ota_pkg_step_t *st = &p->manifest.steps[sidx];
    if (st->received) {
        set_err(p, OTA_PKG_ERR_UNEXPECTED, "duplicate tar member");
        return OTA_PKG_ERR_UNEXPECTED;
    }
    if (size != st->size) {
        set_err(p, OTA_PKG_ERR_SIZE, "member size mismatch");
        return OTA_PKG_ERR_SIZE;
    }

    /* Mode B canonical ordering: no non-FW member may follow fw_flash */
    if (p->opts.mode == OTA_PKG_MODE_STREAM && p->fw_started && st->op != OTA_OP_FW_FLASH) {
        set_err(p, OTA_PKG_ERR_ORDER, "non-fw member after fw_flash");
        return OTA_PKG_ERR_ORDER;
    }

    st->tar_data_off = p->tar_byte_pos;
    p->cur_kind = MEMBER_STEP;
    p->cur_step_idx = (int8_t)sidx;
    sha256_init(&p->member_sha);

    if (st->op == OTA_OP_FW_FLASH) {
        if (!p->io.fw_begin || !p->io.fw_write || !p->io.fw_finish) {
            set_err(p, OTA_PKG_ERR_FW, "fw slot callbacks missing");
            return OTA_PKG_ERR_FW;
        }
        p->phase = OTA_PHASE_FLASHING_FW;
        emit_state_ev(p);
        const uint8_t *base_sha = p->manifest.has_target_base_fw_sha256
                                      ? p->manifest.target_base_fw_sha256
                                      : (st->has_base_sha256 ? st->base_sha256 : NULL);
        const uint8_t *tgt_sha = st->has_target_sha256 ? st->target_sha256 : NULL;
        if (p->io.fw_begin(p->io.ctx, size, st->encoding, base_sha, tgt_sha, st->target_size) != 0) {
            set_err(p, OTA_PKG_ERR_FW, "fw_begin failed");
            return OTA_PKG_ERR_FW;
        }
        p->fw_started = true;
        return 0;
    }

    /* Mode A (SD-staged): verify SHA-256 in-place and index tar_data_off, ZERO LFS writes! */
    if (p->opts.mode == OTA_PKG_MODE_SD) {
        ota_phase_t next_p = (st->op == OTA_OP_CFG_PUT) ? OTA_PHASE_STAGING_CFG : OTA_PHASE_STAGING_FILES;
        if (p->phase != next_p) {
            p->phase = next_p;
            emit_state_ev(p);
        }
        return 0;
    }

    /* Mode B (Zero-staging streaming): stage to LittleFS */
    if (st->op == OTA_OP_CFG_PUT && st->phase == OTA_STEP_PHASE_PRE_REBOOT) {
        if (p->phase != OTA_PHASE_STAGING_CFG) {
            p->phase = OTA_PHASE_STAGING_CFG;
            emit_state_ev(p);
        }
        if (st->backup) {
            if (backup_cfg_target(p, st->dst) != OTA_PKG_OK) {
                set_err(p, OTA_PKG_ERR_IO, "cfg backup failed");
                return OTA_PKG_ERR_IO;
            }
        }
    } else {
        if (p->phase != OTA_PHASE_STAGING_FILES) {
            p->phase = OTA_PHASE_STAGING_FILES;
            emit_state_ev(p);
        }
    }

    if (!ota_pkg_step_staged_path((uint8_t)sidx, st, p->dst_stage_path, sizeof p->dst_stage_path)) {
        set_err(p, OTA_PKG_ERR_IO, "stage path overflow");
        return OTA_PKG_ERR_IO;
    }
    int tn = snprintf(p->dst_tmp_path, sizeof p->dst_tmp_path, "%s.tmp", p->dst_stage_path);
    if (tn <= 0 || (size_t)tn >= sizeof p->dst_tmp_path) {
        set_err(p, OTA_PKG_ERR_IO, "tmp path overflow");
        return OTA_PKG_ERR_IO;
    }
    ensure_parents(&p->io, p->dst_stage_path);
    if (!p->io.fs_open_write) {
        set_err(p, OTA_PKG_ERR_IO, "fs_open_write missing");
        return OTA_PKG_ERR_IO;
    }
    p->dst_handle = p->io.fs_open_write(p->io.ctx, p->dst_tmp_path);
    if (!p->dst_handle) {
        set_err(p, OTA_PKG_ERR_IO, "failed to open stage file");
        return OTA_PKG_ERR_IO;
    }
    return 0;
}

static int on_member_write(void *ctx, const uint8_t *data, size_t len) {
    ota_pkg_t *p = (ota_pkg_t *)ctx;
    if (len == 0) return 0;

    if (p->cur_kind == MEMBER_MANIFEST) {
        if (p->manifest_len + len > OTA_PKG_MANIFEST_MAX) {
            set_err(p, OTA_PKG_ERR_MANIFEST, "manifest overflow");
            return OTA_PKG_ERR_MANIFEST;
        }
        memcpy(p->manifest_buf + p->manifest_len, data, len);
        p->manifest_len += (uint32_t)len;
        sha256_update(&p->member_sha, data, len);
        return 0;
    }

    if (p->cur_kind == MEMBER_SIG) {
        if (p->sig_len + len > OTA_PKG_SIG_LEN) {
            set_err(p, OTA_PKG_ERR_SIG, "sig overflow");
            return OTA_PKG_ERR_SIG;
        }
        memcpy(p->sig_buf + p->sig_len, data, len);
        p->sig_len += (uint32_t)len;
        return 0;
    }

    if (p->cur_kind == MEMBER_STEP && p->cur_step_idx >= 0) {
        const ota_pkg_step_t *st = &p->manifest.steps[p->cur_step_idx];
        sha256_update(&p->member_sha, data, len);
        p->member_bytes += (uint32_t)len;

        if (st->op == OTA_OP_FW_FLASH) {
            if (p->io.fw_write(p->io.ctx, data, len) != 0) {
                set_err(p, OTA_PKG_ERR_FW, "fw_write failed");
                return OTA_PKG_ERR_FW;
            }
            return 0;
        }

        if (p->opts.mode == OTA_PKG_MODE_STREAM && p->dst_handle) {
            if (p->io.fs_write(p->io.ctx, p->dst_handle, data, len) < 0) {
                set_err(p, OTA_PKG_ERR_IO, "stage write failed");
                return OTA_PKG_ERR_IO;
            }
        }
        return 0;
    }

    return 0;
}

static int on_member_end(void *ctx, const char *path, bool ok) {
    (void)path;
    ota_pkg_t *p = (ota_pkg_t *)ctx;

    if (!ok) {
        if (p->dst_handle) {
            (void)p->io.fs_close(p->io.ctx, p->dst_handle, true);
            p->dst_handle = NULL;
            if (p->io.fs_remove && p->dst_tmp_path[0]) {
                (void)p->io.fs_remove(p->io.ctx, p->dst_tmp_path);
            }
            p->dst_tmp_path[0] = '\0';
        }
        return 0;
    }

    if (p->cur_kind == MEMBER_MANIFEST) {
        p->manifest_buf[p->manifest_len] = '\0';
        sha256_final(&p->member_sha, p->manifest_sha256);
        int rc = ota_pkg_parse_manifest((const char *)p->manifest_buf, p->manifest_len,
                                        &p->manifest, p->err_msg, sizeof p->err_msg);
        if (rc != OTA_PKG_OK) {
            set_err(p, rc, p->err_msg[0] ? p->err_msg : "invalid manifest.json");
            return rc;
        }
        p->manifest_parsed = true;
        emit_state_ev(p);
        return 0;
    }

    if (p->cur_kind == MEMBER_SIG) {
        if (p->sig_len != OTA_PKG_SIG_LEN ||
            !verify_manifest_ecdsa(p, p->manifest_sha256, p->sig_buf)) {
            record_fail_target(p, "manifest", "manifest.sig");
            set_err(p, OTA_PKG_ERR_SIG, "manifest.sig verification failed");
            return OTA_PKG_ERR_SIG;
        }
        p->sig_verified = true;
        p->verified_count++;
        emit_verify_ev(p, 0, "manifest", "verify_sig", "manifest.sig",
                       OTA_PKG_SIG_LEN, OTA_PKG_SIG_LEN);
        return run_preflight(p);
    }

    if (p->cur_kind == MEMBER_STEP && p->cur_step_idx >= 0) {
        ota_pkg_step_t *st = &p->manifest.steps[p->cur_step_idx];
        const char *target_label = st->dst[0] ? st->dst : st->file;
        uint8_t digest[32];
        sha256_final(&p->member_sha, digest);
        if (memcmp(digest, st->sha256, 32) != 0) {
            if (p->dst_handle) {
                (void)p->io.fs_close(p->io.ctx, p->dst_handle, true);
                p->dst_handle = NULL;
                if (p->io.fs_remove && p->dst_tmp_path[0]) {
                    (void)p->io.fs_remove(p->io.ctx, p->dst_tmp_path);
                }
            }
            record_fail_target(p, st->id, target_label);
            set_err(p, OTA_PKG_ERR_HASH, "member sha256 mismatch");
            return OTA_PKG_ERR_HASH;
        }
        p->verified_count++;
        emit_verify_ev(p, p->cur_step_idx, st->id, "verify_member", target_label,
                       st->size, st->size);

        if (p->opts.mode == OTA_PKG_MODE_STREAM && p->dst_handle) {
            if (p->io.fs_close(p->io.ctx, p->dst_handle, false) < 0) {
                p->dst_handle = NULL;
                if (p->io.fs_remove) (void)p->io.fs_remove(p->io.ctx, p->dst_tmp_path);
                set_err(p, OTA_PKG_ERR_IO, "stage close failed");
                return OTA_PKG_ERR_IO;
            }
            p->dst_handle = NULL;
            if (p->io.fs_replace(p->io.ctx, p->dst_tmp_path, p->dst_stage_path) < 0) {
                if (p->io.fs_remove) (void)p->io.fs_remove(p->io.ctx, p->dst_tmp_path);
                set_err(p, OTA_PKG_ERR_IO, "stage rename failed");
                return OTA_PKG_ERR_IO;
            }
            p->dst_tmp_path[0] = '\0';
            if (st->op == OTA_OP_COPROC_FLASH) {
                p->coproc_staged = true;
                p->coproc_is_zlib = (st->encoding == OTA_ENC_ZLIB);
                p->coproc_staged_target = st->coproc_target;
            } else {
                track_staged_file(p, p->dst_stage_path);
            }
        }

        st->received = true;
        emit_progress_ev(p, p->cur_step_idx, st->size, st->size);
        return 0;
    }

    return 0;
}

/* ---------- Public lifecycle API ---------- */

void ota_pkg_opts_init(ota_pkg_opts_t *opts) {
    if (!opts) return;
    memset(opts, 0, sizeof *opts);
    opts->mode = OTA_PKG_MODE_STREAM;
    opts->allow_unsigned = false;
    opts->dev_unsigned_enabled = (CONFIG_PEX_ALLOW_UNSIGNED != 0);
    opts->arm_default = true;
    opts->reboot_default = true;
    opts->active_slot = 0;
    opts->target_slot = 1;
}

int ota_pkg_init(ota_pkg_t *p, const ota_pkg_io_t *io, const ota_pkg_opts_t *opts) {
    if (!p || !io) return OTA_PKG_ERR_ARG;
    memset(p, 0, sizeof *p);
    p->io = *io;
    if (opts) {
        p->opts = *opts;
        if (opts->tar_path) {
            snprintf(p->tar_path, sizeof p->tar_path, "%s", opts->tar_path);
            p->opts.tar_path = p->tar_path;
        }
        if (opts->board) {
            snprintf(p->local_board, sizeof p->local_board, "%s", opts->board);
            p->opts.board = p->local_board;
        }
        if (opts->arch) {
            snprintf(p->local_arch, sizeof p->local_arch, "%s", opts->arch);
            p->opts.arch = p->local_arch;
        }
        if (opts->pex_arch) {
            snprintf(p->local_pex_arch, sizeof p->local_pex_arch, "%s", opts->pex_arch);
            p->opts.pex_arch = p->local_pex_arch;
        }
    } else {
        ota_pkg_opts_init(&p->opts);
    }
    p->phase = OTA_PHASE_RECEIVING;
    p->cur_step_idx = -1;
    p->manifest.fw_step_idx = -1;
    fs_untar_init(&p->untar, on_member_begin, on_member_write, on_member_end, p);
    return OTA_PKG_OK;
}

int ota_pkg_feed(ota_pkg_t *p, const uint8_t *data, size_t len) {
    if (!p) return OTA_PKG_ERR_ARG;
    if (p->aborted || p->err_code != OTA_PKG_OK) {
        return p->err_code ? p->err_code : OTA_PKG_ERR_TAR;
    }
    if (len == 0) return OTA_PKG_OK;
    if (!data) {
        set_err(p, OTA_PKG_ERR_ARG, "null data");
        ota_pkg_abort(p);
        return OTA_PKG_ERR_ARG;
    }

    /* Slice feed at tar header/data/pad boundaries so p->tar_byte_pos is exact
     * at every begin_cb invocation (needed for Mode A zero-copy offset indexing). */
    const uint8_t *ptr = data;
    size_t rem = len;
    while (rem > 0) {
        size_t step;
        if (p->untar.data_left > 0) {
            step = rem < p->untar.data_left ? rem : p->untar.data_left;
        } else if (p->untar.pad_left > 0) {
            step = rem < p->untar.pad_left ? rem : p->untar.pad_left;
        } else if (p->untar.hdr_len < 512u) {
            size_t need = 512u - p->untar.hdr_len;
            step = rem < need ? rem : need;
        } else {
            step = rem;
        }
        p->tar_byte_pos += (uint32_t)step;
        int rc = fs_untar_feed(&p->untar, ptr, step);
        if (rc < 0) {
            int err = p->err_code != OTA_PKG_OK ? p->err_code : OTA_PKG_ERR_TAR;
            if (p->err_code == OTA_PKG_OK) {
                set_err(p, OTA_PKG_ERR_TAR, p->untar.err[0] ? p->untar.err : "tar parse error");
            }
            ota_pkg_abort(p);
            return err;
        }
        ptr += step;
        rem -= step;
    }
    return OTA_PKG_OK;
}

static int apply_sd_cfg_file(ota_pkg_t *p, const ota_pkg_step_t *st) {
    if (!p->io.sd_read_at || !p->tar_path[0]) return OTA_PKG_ERR_IO;
    char tmp[OTA_PKG_PATH_MAX + 8];
    int tn = snprintf(tmp, sizeof tmp, "%s.tmp", st->dst);
    if (tn <= 0 || (size_t)tn >= sizeof tmp) return OTA_PKG_ERR_IO;
    ensure_parents(&p->io, st->dst);
    void *wh = p->io.fs_open_write(p->io.ctx, tmp);
    if (!wh) return OTA_PKG_ERR_IO;

    uint32_t left = st->size;
    uint32_t off = st->tar_data_off;
    uint8_t buf[512];
    sha256_ctx_t sc;
    sha256_init(&sc);
    int rc = OTA_PKG_OK;
    while (left > 0) {
        size_t chunk = left < sizeof(buf) ? left : sizeof(buf);
        int r = p->io.sd_read_at(p->io.ctx, p->tar_path, off, buf, chunk);
        if (r <= 0) { rc = OTA_PKG_ERR_IO; break; }
        sha256_update(&sc, buf, (size_t)r);
        if (p->io.fs_write(p->io.ctx, wh, buf, (size_t)r) < 0) { rc = OTA_PKG_ERR_IO; break; }
        off += (uint32_t)r;
        left -= (uint32_t)r;
    }
    if (rc != OTA_PKG_OK) {
        (void)p->io.fs_close(p->io.ctx, wh, true);
        if (p->io.fs_remove) (void)p->io.fs_remove(p->io.ctx, tmp);
        return rc;
    }
    uint8_t digest[32];
    sha256_final(&sc, digest);
    if (memcmp(digest, st->sha256, 32) != 0) {
        (void)p->io.fs_close(p->io.ctx, wh, true);
        if (p->io.fs_remove) (void)p->io.fs_remove(p->io.ctx, tmp);
        return OTA_PKG_ERR_HASH;
    }
    if (p->io.fs_close(p->io.ctx, wh, false) < 0) {
        if (p->io.fs_remove) (void)p->io.fs_remove(p->io.ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    if (p->io.fs_replace(p->io.ctx, tmp, st->dst) < 0) {
        if (p->io.fs_remove) (void)p->io.fs_remove(p->io.ctx, tmp);
        return OTA_PKG_ERR_IO;
    }
    return OTA_PKG_OK;
}

static int write_initial_state_json(ota_pkg_t *p, uint8_t next_step) {
    char buf[3072];
    char mhex[65];
    ota_hex_encode(p->manifest_sha256, 32, mhex);
    uint32_t tbyb_ms = (p->manifest.tbyb.present ? p->manifest.tbyb.timeout_s : 180u) * 1000u;

    /* Determine initial coproc target if a coproc_flash step is declared */
    ota_coproc_target_t coproc_tgt = OTA_COPROC_ESP32C6;
    for (uint8_t i = 0; i < p->manifest.step_count; i++) {
        if (p->manifest.steps[i].op == OTA_OP_COPROC_FLASH) {
            coproc_tgt = (ota_coproc_target_t)p->manifest.steps[i].coproc_target;
            break;
        }
    }

    int pos = snprintf(
        buf, sizeof buf,
        "{\"schema\":\"btgw.ota.state.v1\",\"pkg_id\":\"%s\",\"version\":\"%s\","
        "\"mode\":\"%s\",\"tar_path\":\"%s\",\"manifest_sha256\":\"%s\","
        "\"phase\":\"armed\",\"next_step\":%u,\"armed_slot\":%d,\"prev_slot\":%d,"
        "\"has_fw_flash\":%s,\"coproc_flashed\":false,\"coproc_rollback_needed\":false,"
        "\"coproc_target\":\"%s\",\"cfg_backed_up\":[",
        p->manifest.pkg_id,
        p->manifest.version,
        p->opts.mode == OTA_PKG_MODE_SD ? "sd" : "stream",
        p->tar_path,
        mhex,
        (unsigned)next_step,
        (int)p->opts.target_slot,
        (int)p->opts.active_slot,
        p->manifest.has_fw_flash ? "true" : "false",
        ota_coproc_target_name(coproc_tgt));
    if (pos < 0 || (size_t)pos >= sizeof buf) return OTA_PKG_ERR_IO;

    for (uint8_t i = 0; i < p->cfg_backed_up_count; i++) {
        int n = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s\"%s\"",
                         i ? "," : "", p->cfg_backed_up[i]);
        if (n < 0 || (size_t)(pos + n) >= sizeof buf) return OTA_PKG_ERR_IO;
        pos += n;
    }
    int n = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "],\"cfg_created\":[");
    if (n < 0 || (size_t)(pos + n) >= sizeof buf) return OTA_PKG_ERR_IO;
    pos += n;

    for (uint8_t i = 0; i < p->cfg_created_count; i++) {
        n = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s\"%s\"",
                     i ? "," : "", p->cfg_created[i]);
        if (n < 0 || (size_t)(pos + n) >= sizeof buf) return OTA_PKG_ERR_IO;
        pos += n;
    }
    n = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "],\"step_offsets\":[");
    if (n < 0 || (size_t)(pos + n) >= sizeof buf) return OTA_PKG_ERR_IO;
    pos += n;

    for (uint8_t i = 0; i < p->manifest.step_count; i++) {
        n = snprintf(buf + pos, sizeof(buf) - (size_t)pos, "%s%lu",
                     i ? "," : "", (unsigned long)p->manifest.steps[i].tar_data_off);
        if (n < 0 || (size_t)(pos + n) >= sizeof buf) return OTA_PKG_ERR_IO;
        pos += n;
    }
    n = snprintf(buf + pos, sizeof(buf) - (size_t)pos,
                 "],\"tbyb_deadline_ms\":%lu,\"error\":\"\"}",
                 (unsigned long)tbyb_ms);
    if (n < 0 || (size_t)(pos + n) >= sizeof buf) return OTA_PKG_ERR_IO;
    pos += n;

    return write_atomic_buf(&p->io, "ota/state.json", (const uint8_t *)buf, (size_t)pos);
}

int ota_pkg_finish(ota_pkg_t *p, ota_pkg_result_t *out_res) {
    if (!p) return OTA_PKG_ERR_ARG;
    if (p->aborted || p->err_code != OTA_PKG_OK) {
        return p->err_code ? p->err_code : OTA_PKG_ERR_TAR;
    }

    if (fs_untar_finish(&p->untar) != 0) {
        set_err(p, OTA_PKG_ERR_TAR, p->untar.err[0] ? p->untar.err : "truncated tar");
        ota_pkg_abort(p);
        return OTA_PKG_ERR_TAR;
    }

    if (!p->manifest_parsed) {
        set_err(p, OTA_PKG_ERR_MANIFEST, "missing manifest.json");
        ota_pkg_abort(p);
        return OTA_PKG_ERR_MANIFEST;
    }

    /* Handle manifest-only (e.g. file_delete-only) unsigned package at EOF */
    if (!p->sig_verified) {
        if (!unsigned_policy_enabled(p) ||
            p->manifest.has_fw_flash ||
            p->manifest.has_coproc_flash) {
            set_err(p, OTA_PKG_ERR_SIG, "manifest.sig required");
            ota_pkg_abort(p);
            return OTA_PKG_ERR_SIG;
        }
        p->sig_verified = true;
    }
    if (!p->preflight_done) {
        int pf = run_preflight(p);
        if (pf != OTA_PKG_OK) {
            ota_pkg_abort(p);
            return pf;
        }
    }

    /* Verify all required file-backed steps were received */
    bool has_pre_confirm = false;
    bool has_post_confirm = false;
    uint8_t first_post_step = p->manifest.step_count;
    for (uint8_t i = 0; i < p->manifest.step_count; i++) {
        const ota_pkg_step_t *st = &p->manifest.steps[i];
        if (step_needs_member(st->op) && !st->received && !st->optional) {
            set_err(p, OTA_PKG_ERR_INCOMPLETE, "missing required package member");
            ota_pkg_abort(p);
            return OTA_PKG_ERR_INCOMPLETE;
        }
        if (st->phase == OTA_STEP_PHASE_PRE_CONFIRM) {
            has_pre_confirm = true;
        }
        if (st->phase == OTA_STEP_PHASE_POST_CONFIRM) {
            if (!has_post_confirm) first_post_step = i;
            has_post_confirm = true;
        }
    }

    /* Finalize inactive FW slot (inner ECDSA verification + sector 0 commit) */
    if (p->fw_started) {
        if (p->io.fw_finish(p->io.ctx, p->fw_hash) != 0) {
            set_err(p, OTA_PKG_ERR_FW, "fw verification failed");
            ota_pkg_abort(p);
            return OTA_PKG_ERR_FW;
        }
        p->fw_finished = true;
    }

    /* Mode B persists manifest.json for post-reboot ota_tbyb (verified by manifest_sha256).
     * Mode A reads manifest.json directly from tar_path on SD (zero LFS extraction). */
    if (p->opts.mode == OTA_PKG_MODE_STREAM) {
        if (write_atomic_buf(&p->io, "ota/manifest.json",
                             p->manifest_buf, p->manifest_len) != OTA_PKG_OK) {
            set_err(p, OTA_PKG_ERR_IO, "failed to save ota/manifest.json");
            ota_pkg_abort(p);
            return OTA_PKG_ERR_IO;
        }
    } else {
        /* Mode A: backup existing pre_reboot configs NOW (before state.json & live move) */
        for (uint8_t i = 0; i < p->manifest.step_count; i++) {
            const ota_pkg_step_t *st = &p->manifest.steps[i];
            if (st->op == OTA_OP_CFG_PUT && st->phase == OTA_STEP_PHASE_PRE_REBOOT &&
                st->received && st->backup) {
                if (backup_cfg_target(p, st->dst) != OTA_PKG_OK) {
                    set_err(p, OTA_PKG_ERR_IO, "cfg backup failed");
                    ota_pkg_abort(p);
                    return OTA_PKG_ERR_IO;
                }
            }
        }
    }

    /* Write ota/state.json (phase: "armed") BEFORE moving staged pre_reboot configs
     * into live cfg/ so a power cut mid-move still recovers cleanly via ota_tbyb_boot_recover. */
    p->phase = OTA_PHASE_ARMED;
    if (write_initial_state_json(p, first_post_step) != OTA_PKG_OK) {
        set_err(p, OTA_PKG_ERR_IO, "failed to write ota/state.json");
        ota_pkg_abort(p);
        return OTA_PKG_ERR_IO;
    }

    /* Move staged pre_reboot configs into live cfg/ */
    for (uint8_t i = 0; i < p->manifest.step_count; i++) {
        const ota_pkg_step_t *st = &p->manifest.steps[i];
        if (st->op == OTA_OP_CFG_PUT && st->phase == OTA_STEP_PHASE_PRE_REBOOT && st->received) {
            if (p->opts.mode == OTA_PKG_MODE_STREAM) {
                char sp[OTA_PKG_PATH_MAX];
                if (!ota_pkg_step_staged_path(i, st, sp, sizeof sp)) {
                    set_err(p, OTA_PKG_ERR_IO, "cfg stage path error");
                    return OTA_PKG_ERR_IO;
                }
                ensure_parents(&p->io, st->dst);
                if (p->io.fs_replace(p->io.ctx, sp, st->dst) < 0) {
                    set_err(p, OTA_PKG_ERR_IO, "cfg atomic replace failed");
                    return OTA_PKG_ERR_IO;
                }
            } else {
                int rc = apply_sd_cfg_file(p, st);
                if (rc != OTA_PKG_OK) {
                    set_err(p, rc, "sd cfg apply failed");
                    return rc;
                }
            }
        }
    }

    p->finished = true;
    emit_state_ev(p);

    if (out_res) {
        memset(out_res, 0, sizeof *out_res);
        snprintf(out_res->pkg_id, sizeof out_res->pkg_id, "%s", p->manifest.pkg_id);
        snprintf(out_res->version, sizeof out_res->version, "%s", p->manifest.version);
        out_res->mode = p->opts.mode;
        memcpy(out_res->manifest_sha256, p->manifest_sha256, 32);
        memcpy(out_res->fw_hash, p->fw_hash, 32);
        out_res->verified_count = p->verified_count;
        out_res->has_fw_flash = p->manifest.has_fw_flash;
        if (p->manifest.has_fw_flash && p->manifest.fw_step_idx >= 0) {
            const ota_pkg_step_t *fw = &p->manifest.steps[p->manifest.fw_step_idx];
            out_res->arm = fw->arm;
            out_res->reboot = fw->reboot;
        } else {
            out_res->arm = false;
            out_res->reboot = false;
        }
        out_res->has_post_confirm = has_post_confirm;
        out_res->needs_tbyb = p->manifest.has_fw_flash || p->manifest.tbyb.present || has_pre_confirm;
    }

    return OTA_PKG_OK;
}

void ota_pkg_abort(ota_pkg_t *p) {
    if (!p || p->aborted) return;
    p->aborted = true;
    fs_untar_abort(&p->untar);

    if (p->dst_handle) {
        (void)p->io.fs_close(p->io.ctx, p->dst_handle, true);
        p->dst_handle = NULL;
    }
    if (p->io.fs_remove && p->dst_tmp_path[0]) {
        (void)p->io.fs_remove(p->io.ctx, p->dst_tmp_path);
        p->dst_tmp_path[0] = '\0';
    }
    if (p->fw_started && !p->fw_finished && p->io.fw_abort) {
        p->io.fw_abort(p->io.ctx);
        p->fw_started = false;
    }

    /* Clean every staged file we created (live configs were never touched) */
    if (p->io.fs_remove) {
        for (uint8_t i = 0; i < p->staged_file_count; i++) {
            (void)p->io.fs_remove(p->io.ctx, p->staged_files[i]);
        }
        if (p->coproc_staged) {
            const char *cdir = (p->coproc_staged_target == OTA_COPROC_CYW43439) ? "fw/cyw43" : "fw/c6";
            char cpath[40];
            snprintf(cpath, sizeof cpath, "%s/%s", cdir,
                     p->coproc_is_zlib ? "pending.bin.z" : "pending.bin");
            (void)p->io.fs_remove(p->io.ctx, cpath);
        }
        for (uint8_t i = 0; i < p->cfg_backed_up_count; i++) {
            char bak[OTA_PKG_PATH_MAX + 12];
            int n = snprintf(bak, sizeof bak, "ota/bak/%s", p->cfg_backed_up[i]);
            if (n > 0 && (size_t)n < sizeof bak) {
                (void)p->io.fs_remove(p->io.ctx, bak);
            }
        }
        (void)p->io.fs_remove(p->io.ctx, "ota/manifest.json.tmp");
        (void)p->io.fs_remove(p->io.ctx, "ota/manifest.json");
    }
    if (p->io.fs_remove_tree) {
        (void)p->io.fs_remove_tree(p->io.ctx, "ota/stage");
        (void)p->io.fs_remove_tree(p->io.ctx, "ota/bak");
    }
}
