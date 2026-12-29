/* One outgoing websocket per peer mDNS name.
 *
 * The browser keeps the socket it opened to this board. A text frame whose
 * first key is "node" is for another board: node is removed, the id is
 * replaced with one this board owns, and the frame is written on a raw
 * client websocket to that peer. The peer runs it locally because the
 * frame has no node. Replies come back on that socket; this board puts
 * node back and restores the browser id, and sends that only to the
 * client that asked. Events are filtered per client subscription mask.
 *
 * Output buffering uses a compact length-prefixed byte FIFO (~4.5 KB) with
 * reply-priority eviction: unsolicited events are evicted before replies,
 * and if the FIFO is packed with replies an immediate peer_fwd_busy error
 * is returned instead of silently dropping and stalling the caller for 10 s.
 * on_recv() wakes poll_task immediately via xTaskNotifyGive() so replies
 * drain in <1 ms instead of waiting for the 15 ms poll cadence.
 */
#include "sdkconfig.h"
#include "peer_fwd.h"

#include "api/pipe_sub.h"
#include "api/topic_mask.h"
#include "ble_pex.h"
#include "http_api.h"
#include "mdns_adv.h"
#include "net/peer_fwd_msg.h"
#include "serial_cli.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/tcp.h"
#include "lwip/tcpip.h"

static const char *TAG = "peer";

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_len(const char *json, const char *path);
int pex_json_int(const char *json, const char *path, int64_t *out);
int pex_json_bool(const char *json, const char *path, int *out);

#define NFWD            CONFIG_BTGW_PEER_FWD_LINKS
#define NMAP            8
#define DIAL_US         (2500LL * 1000)
#define CALL_US         (10LL * 1000 * 1000)
#define IDLE_US         (60LL * 1000 * 1000)
#define RX              3584
#define PEND            1600
#define HDR             240
#define ERR_N           NMAP
#define ERR_LINE        224
#define MAX_LINE        (RX + 96)
#define OUT_FIFO_BYTES  4608
#define PEER_MAX_CSUBS  6
#define SAVED_CSUBS_N   4
#define NRID            12
#define RID_IDLE_US     (30LL * 1000 * 1000)

enum { ST_SYN = 1, ST_HS = 2, ST_UP = 3 };
enum { DST_BROADCAST = 0, DST_WS_FD = 1, DST_CB = 2 };

typedef struct {
    bool used;
    uint8_t cli_type;
    int32_t cli_id;
    uintptr_t epoch;
    uint16_t mask;
    bool allow_pex;
    char pex_json[256];
} csub_t;

typedef struct {
    bool used;
    uint8_t slot;
    uint8_t firmware;
    int fd;
    uintptr_t epoch;
    long browser_id;
    uint16_t peer_id;
    int64_t last_us;
    peer_fwd_on_reply fn;
    void *user;
} rid_map_t;

typedef struct {
    bool used;
    char name[64];
    csub_t sub;
} saved_csub_t;

typedef struct {
    bool used;
    uint8_t state;
    uint8_t bad;
    char name[64];
    char ip[16];
    uint16_t port;
    struct tcp_pcb *pcb;
    int64_t t0;
    int64_t last_used;
    int64_t last_rpc;
    char hdr[HDR];
    uint16_t hdr_len;
    uint8_t ph[8];
    uint8_t ph_got;
    uint8_t ph_need;
    uint8_t opcode;
    uint8_t in_pay;
    uint16_t pay_len;
    uint16_t pay_got;
    uint32_t skip_rem;
    csub_t csubs[PEER_MAX_CSUBS];
    uint16_t want_mask;
    uint16_t sent_mask;
    bool sent_mask_valid;
    char pay[RX + 1];
} slot_t;

typedef struct {
    bool used;
    uint8_t slot;
    uint8_t firmware;
    int fd;
    uintptr_t epoch;
    long browser_id;
    uint16_t peer_id;
    int64_t t0;
    peer_fwd_on_reply fn;
    void *user;
} map_t;

typedef struct {
    int fd;
    uintptr_t epoch;
    peer_fwd_on_reply fn;
    void *user;
    char line[ERR_LINE];
} err_item_t;

typedef struct {
    uint16_t len;
    uint16_t topic_bit;
    uint8_t kind;      /* 1 = reply, 2 = event */
    uint8_t dst_type;  /* DST_BROADCAST, DST_WS_FD, DST_CB */
    uint8_t slot;
    uint8_t _pad;
    union {
        struct {
            int32_t fd;
            uintptr_t epoch;
        } ws;
        struct {
            peer_fwd_on_reply fn;
            void *user;
        } cb;
    } dst;
} fifo_hdr_t;

static slot_t slots[NFWD];
static map_t maps[NMAP];
static rid_map_t rid_maps[NRID];
static saved_csub_t saved_csubs[SAVED_CSUBS_N];
static uint16_t next_id = 1;
static httpd_handle_t srv;
static TaskHandle_t poll_task_handle;

/* Held only while one handshake has not yet reached " 101 ". */
static char pend[PEND];
static int pend_on;
static int pend_si;
static uint16_t pend_peer;

static err_item_t errs[ERR_N];
static int err_head, err_n;
static uint8_t out_fifo[OUT_FIFO_BYTES];
static size_t out_fifo_used;
static int out_posted;
static int draining;
static char sending[MAX_LINE];
static char scratch[PEND];
static uint8_t wire[PEND + 8];

static void core_lock(void) { LOCK_TCPIP_CORE(); }
static void core_unlock(void) { UNLOCK_TCPIP_CORE(); }

static int64_t mono(void) { return esp_timer_get_time(); }

void peer_fwd_set_poll_task(TaskHandle_t task) { poll_task_handle = task; }

static void wake_poll_task(void) {
    TaskHandle_t t = poll_task_handle;
    if (t) xTaskNotifyGive(t);
}

static void epoch_noop(void *ctx) { (void)ctx; }

static uintptr_t epoch_of(int fd) {
    void *ctx;
    static uintptr_t next = 1;
    uintptr_t e;
    if (!srv || fd < 0) return 0;
    ctx = httpd_sess_get_ctx(srv, fd);
    if (ctx) return (uintptr_t)ctx;
    e = next++;
    if (next == 0) next = 1;
    httpd_sess_set_ctx(srv, fd, (void *)e, epoch_noop);
    return e;
}

static void send_ws_one(int fd, uintptr_t epoch, const char *line, size_t len) {
    httpd_ws_frame_t frame;
    if (!srv || !line || fd < 0 || !epoch) return;
    if (httpd_ws_get_fd_info(srv, fd) != HTTPD_WS_CLIENT_WEBSOCKET) return;
    if ((uintptr_t)httpd_sess_get_ctx(srv, fd) != epoch) return;
    memset(&frame, 0, sizeof frame);
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = (uint8_t *)line;
    frame.len = len;
    httpd_ws_send_frame_async(srv, fd, &frame);
}

static void reply_now(int fd, uintptr_t epoch, peer_fwd_on_reply fn, void *user,
                      const char *name, long id, const char *code, const char *msg) {
    char line[ERR_LINE];
    int n = snprintf(line, sizeof line,
                     "{\"node\":\"%s\",\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                     name ? name : "", id, code ? code : "error", msg ? msg : "");
    if (n <= 0) return;
    if (fn) fn(line, user);
    else send_ws_one(fd, epoch, line, (size_t)n);
}

static int err_push(int fd, uintptr_t epoch, peer_fwd_on_reply fn, void *user, const char *line) {
    err_item_t *e;
    size_t n;
    if (!line) return 0;
    n = strlen(line);
    if (n >= ERR_LINE) n = ERR_LINE - 1;
    if (err_n >= ERR_N) {
        err_head = (err_head + 1) % ERR_N;
        err_n--;
    }
    e = &errs[(err_head + err_n) % ERR_N];
    e->fd = fd;
    e->epoch = epoch;
    e->fn = fn;
    e->user = user;
    memcpy(e->line, line, n);
    e->line[n] = 0;
    err_n++;
    return 1;
}

/* ---- Length-prefixed byte FIFO with reply-priority eviction ------------- */

/* Caller holds core_lock. Evict oldest event (kind == 2). */
static bool fifo_evict_oldest_event(void) {
    size_t off = 0;
    while (off + sizeof(fifo_hdr_t) <= out_fifo_used) {
        fifo_hdr_t h;
        memcpy(&h, out_fifo + off, sizeof h);
        size_t esz = sizeof(fifo_hdr_t) + (size_t)h.len;
        if (off + esz > out_fifo_used) {
            out_fifo_used = off;
            return false;
        }
        if (h.kind == 2) {
            size_t tail = out_fifo_used - (off + esz);
            if (tail) memmove(out_fifo + off, out_fifo + off + esz, tail);
            out_fifo_used -= esz;
            return true;
        }
        off += esz;
    }
    return false;
}

/* Caller holds core_lock. Reserve header + payload bytes at tail of out_fifo.
 * Never evicts replies (kind == 1). Returns pointer to payload destination or NULL. */
static uint8_t *fifo_push_raw(const fifo_hdr_t *hdr) {
    size_t need = sizeof(fifo_hdr_t) + (size_t)hdr->len;
    if (need > OUT_FIFO_BYTES) return NULL;
    while (out_fifo_used + need > OUT_FIFO_BYTES) {
        if (!fifo_evict_oldest_event()) return NULL;
    }
    uint8_t *at = out_fifo + out_fifo_used;
    memcpy(at, hdr, sizeof *hdr);
    out_fifo_used += need;
    return at + sizeof(fifo_hdr_t);
}

/* Caller holds core_lock. Pop front entry into *hdr_out and sending[]. */
static bool fifo_pop(fifo_hdr_t *hdr_out, char *dst, size_t cap) {
    if (out_fifo_used < sizeof(fifo_hdr_t)) {
        out_fifo_used = 0;
        return false;
    }
    memcpy(hdr_out, out_fifo, sizeof *hdr_out);
    size_t esz = sizeof(fifo_hdr_t) + (size_t)hdr_out->len;
    if (esz > out_fifo_used) {
        out_fifo_used = 0;
        return false;
    }
    size_t n = hdr_out->len;
    if (n >= cap) n = cap - 1;
    if (n) memcpy(dst, out_fifo + sizeof(fifo_hdr_t), n);
    dst[n] = '\0';
    hdr_out->len = (uint16_t)n;
    size_t tail = out_fifo_used - esz;
    if (tail) memmove(out_fifo, out_fifo + esz, tail);
    out_fifo_used -= esz;
    return true;
}

static void post_out(void);
static void out_drain(void);

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static const char *first_key(const char *text) {
    const char *p;
    if (!text) return NULL;
    p = skip_ws(text);
    if (*p != '{') return NULL;
    return skip_ws(p + 1);
}

static const char *after_leading_id(const char *text, long *id) {
    const char *p;
    const char *n;
    long v = 0;
    int neg = 0;
    if (!text) return NULL;
    p = skip_ws(text);
    if (*p != '{') return NULL;
    p = skip_ws(p + 1);
    if (strncmp(p, "\"id\"", 4) != 0) return NULL;
    p = skip_ws(p + 4);
    if (*p != ':') return NULL;
    p = skip_ws(p + 1);
    if (*p == '-') { neg = 1; p++; }
    if (*p < '0' || *p > '9') return NULL;
    n = p;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        p++;
    }
    if (p == n) return NULL;
    if (id) *id = neg ? -v : v;
    return p;
}

static int rewrite_id(const char *text, long id, char *dst, size_t cap) {
    const char *rest = after_leading_id(text, NULL);
    int n;
    if (!rest || !dst) return -1;
    n = snprintf(dst, cap, "{\"id\":%ld%s", id, rest);
    if (n < 0 || (size_t)n >= cap) return -1;
    return n;
}

static int host_ok(const char *s) {
    size_t i, n;
    if (!s) return 0;
    n = strlen(s);
    if (!n || n > 63 || s[0] == '-') return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-';
        if (!ok) return 0;
    }
    return 1;
}

/* Masked client text. Same layout as ws_encode_client_text. */
static size_t encode_client(const uint8_t *payload, size_t len, uint8_t *out, size_t cap, uint32_t mask) {
    size_t hdr;
    size_t i;
    uint8_t m[4];
    if (len <= 125) hdr = 6;
    else if (len <= 0xFFFF) hdr = 8;
    else return 0;
    if (cap < hdr + len) return 0;
    out[0] = 0x81;
    if (len <= 125) {
        out[1] = (uint8_t)(0x80 | len);
        m[0] = out[2] = (uint8_t)(mask >> 24);
        m[1] = out[3] = (uint8_t)(mask >> 16);
        m[2] = out[4] = (uint8_t)(mask >> 8);
        m[3] = out[5] = (uint8_t)mask;
    } else {
        out[1] = (uint8_t)(0x80 | 126);
        out[2] = (uint8_t)(len >> 8);
        out[3] = (uint8_t)len;
        m[0] = out[4] = (uint8_t)(mask >> 24);
        m[1] = out[5] = (uint8_t)(mask >> 16);
        m[2] = out[6] = (uint8_t)(mask >> 8);
        m[3] = out[7] = (uint8_t)mask;
    }
    for (i = 0; i < len; i++) out[hdr + i] = payload[i] ^ m[i & 3];
    return hdr + len;
}

/* ---- Per-client upstream sys.sub aggregation (Pipe Protocol v2) --------- */

static void rid_map_record(int si, const map_t *m) {
    if (!m) return;
    int64_t now = mono();
    int pick = -1;
    int64_t oldest = 0;
    for (int i = 0; i < NRID; i++) {
        if (rid_maps[i].used && rid_maps[i].slot == (uint8_t)si && rid_maps[i].peer_id == m->peer_id) {
            pick = i;
            break;
        }
        if (!rid_maps[i].used) { pick = i; break; }
        int64_t age = now - rid_maps[i].last_us;
        if (pick < 0 || age > oldest) { oldest = age; pick = i; }
    }
    if (pick < 0) return;
    rid_maps[pick].used = true;
    rid_maps[pick].slot = (uint8_t)si;
    rid_maps[pick].firmware = m->firmware;
    rid_maps[pick].fd = m->fd;
    rid_maps[pick].epoch = m->epoch;
    rid_maps[pick].browser_id = m->browser_id;
    rid_maps[pick].peer_id = m->peer_id;
    rid_maps[pick].last_us = now;
    rid_maps[pick].fn = m->fn;
    rid_maps[pick].user = m->user;
}

static rid_map_t *rid_map_find(int si, uint16_t peer_id) {
    int64_t now = mono();
    for (int i = 0; i < NRID; i++) {
        if (!rid_maps[i].used) continue;
        if (now - rid_maps[i].last_us > RID_IDLE_US) {
            rid_maps[i].used = false;
            continue;
        }
        if (rid_maps[i].slot == (uint8_t)si && rid_maps[i].peer_id == peer_id) {
            rid_maps[i].last_us = now;
            return &rid_maps[i];
        }
    }
    return NULL;
}

static bool csub_allows_remote_pex(const csub_t *c, const char *topic, size_t tlen) {
    if (!c || !c->allow_pex) return false;
    if (!c->pex_json[0]) return true;
    if (!topic || !tlen) return false;
    if (strstr(c->pex_json, "\"*\"")) return true;
    char needle[48];
    if (tlen + 3u < sizeof needle) {
        needle[0] = '"';
        memcpy(needle + 1, topic, tlen);
        needle[tlen + 1] = '"';
        needle[tlen + 2] = '\0';
        if (strstr(c->pex_json, needle)) return true;
    }
    const char *dot = memchr(topic, '.', tlen);
    if (dot && (size_t)(dot - topic) + 3u < sizeof needle) {
        size_t plen = (size_t)(dot - topic);
        needle[0] = '"';
        memcpy(needle + 1, topic, plen);
        needle[plen + 1] = '"';
        needle[plen + 2] = '\0';
        if (strstr(c->pex_json, needle)) return true;
    }
    return false;
}

/* Caller holds core_lock. */
static uint16_t slot_compute_want(const slot_t *s) {
    uint16_t u = 0;
    for (int i = 0; i < PEER_MAX_CSUBS; i++) {
        if (s->csubs[i].used) {
            u |= s->csubs[i].mask;
        }
    }
    return (uint16_t)(u & TOPIC_MASK_ALL);
}

static bool slot_has_interest(const slot_t *s) {
    for (int i = 0; i < PEER_MAX_CSUBS; i++) {
        if (s->csubs[i].used && (s->csubs[i].mask != 0 || s->csubs[i].allow_pex)) return true;
    }
    return false;
}

static bool csub_allows(const csub_t *csubs, uint8_t cli_type, int32_t cli_id,
                        uintptr_t epoch, uint16_t topic_bit,
                        const char *topic, size_t tlen) {
    for (int i = 0; i < PEER_MAX_CSUBS; i++) {
        if (!csubs[i].used || csubs[i].cli_type != cli_type || csubs[i].cli_id != cli_id) continue;
        if (cli_type == PEER_CLI_WS && csubs[i].epoch && epoch && csubs[i].epoch != epoch) continue;
        if (topic_bit) return (csubs[i].mask & topic_bit) != 0;
        return csub_allows_remote_pex(&csubs[i], topic, tlen);
    }
    return false; /* Pipe Protocol v2: strict default-deny */
}

/* Caller holds core_lock. */
static csub_t *slot_csub_find_or_add(slot_t *s, uint8_t cli_type, int32_t cli_id, uintptr_t epoch) {
    int free_i = -1;
    for (int i = 0; i < PEER_MAX_CSUBS; i++) {
        if (s->csubs[i].used && s->csubs[i].cli_type == cli_type && s->csubs[i].cli_id == cli_id) {
            s->csubs[i].epoch = epoch;
            return &s->csubs[i];
        }
        if (!s->csubs[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) return NULL;
    memset(&s->csubs[free_i], 0, sizeof s->csubs[free_i]);
    s->csubs[free_i].used = true;
    s->csubs[free_i].cli_type = cli_type;
    s->csubs[free_i].cli_id = cli_id;
    s->csubs[free_i].epoch = epoch;
    s->csubs[free_i].mask = 0u;
    return &s->csubs[free_i];
}

/* Caller holds core_lock. */
static saved_csub_t *saved_csub_find_or_add(const char *name, uint8_t cli_type, int32_t cli_id, uintptr_t epoch) {
    int free_i = -1;
    for (int i = 0; i < SAVED_CSUBS_N; i++) {
        if (saved_csubs[i].used &&
            strcasecmp(saved_csubs[i].name, name) == 0 &&
            saved_csubs[i].sub.cli_type == cli_type &&
            saved_csubs[i].sub.cli_id == cli_id) {
            saved_csubs[i].sub.epoch = epoch;
            return &saved_csubs[i];
        }
        if (!saved_csubs[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) free_i = 0;
    memset(&saved_csubs[free_i], 0, sizeof saved_csubs[free_i]);
    saved_csubs[free_i].used = true;
    snprintf(saved_csubs[free_i].name, sizeof saved_csubs[free_i].name, "%s", name);
    saved_csubs[free_i].sub.used = true;
    saved_csubs[free_i].sub.cli_type = cli_type;
    saved_csubs[free_i].sub.cli_id = cli_id;
    saved_csubs[free_i].sub.epoch = epoch;
    saved_csubs[free_i].sub.mask = 0u;
    return &saved_csubs[free_i];
}

/* Caller holds core_lock. Move any saved pre-connect csubs for `s->name` into `s`. */
static void slot_import_saved_csubs(slot_t *s) {
    for (int i = 0; i < SAVED_CSUBS_N; i++) {
        if (!saved_csubs[i].used || strcasecmp(saved_csubs[i].name, s->name) != 0) continue;
        csub_t *cs = slot_csub_find_or_add(s, saved_csubs[i].sub.cli_type,
                                           saved_csubs[i].sub.cli_id, saved_csubs[i].sub.epoch);
        if (cs) {
            cs->mask = saved_csubs[i].sub.mask;
            cs->allow_pex = saved_csubs[i].sub.allow_pex;
            snprintf(cs->pex_json, sizeof cs->pex_json, "%s", saved_csubs[i].sub.pex_json);
        }
        saved_csubs[i].used = false;
    }
    s->want_mask = slot_compute_want(s);
}

static int write_masked(slot_t *s, const char *line);

static bool slot_merge_pex_json(const slot_t *s, char *out, size_t cap) {
    if (!s || !out || cap < 3u) return false;
    size_t pos = 0;
    out[pos++] = '{';
    bool any = false;
    for (int i = 0; i < PEER_MAX_CSUBS; i++) {
        if (!s->csubs[i].used || !s->csubs[i].allow_pex) continue;
        const char *pj = s->csubs[i].pex_json;
        size_t len = strlen(pj);
        if (len < 3u || pj[0] != '{' || pj[len - 1] != '}') continue;
        size_t inner = len - 2u;
        if (pos + (any ? 1u : 0u) + inner + 2u > cap) continue;
        if (any) out[pos++] = ',';
        memcpy(out + pos, pj + 1, inner);
        pos += inner;
        any = true;
    }
    out[pos++] = '}';
    out[pos] = '\0';
    return any;
}

/* Caller holds core_lock. Push fire-and-forget v2 sys.sub upstream when ST_UP. */
static void send_upstream_sub(slot_t *s) {
    if (!s || !s->used || s->state != ST_UP) return;
    uint16_t want = slot_compute_want(s);
    char pex_merged[384];
    bool has_pex = slot_merge_pex_json(s, pex_merged, sizeof pex_merged);
    s->want_mask = want;
    if (s->sent_mask_valid && s->sent_mask == want && !has_pex) return;
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"id\":0,\"op\":\"sys.sub\",\"params\":{\"mask\":%u,\"pex\":%s}}",
             (unsigned)want, has_pex ? pex_merged : "{}");
    if (write_masked(s, cmd)) {
        s->sent_mask = want;
        s->sent_mask_valid = true;
    }
}

static void parse_peer_topic_params(const char *frame, uint16_t *bits_out, bool *has_spec_out,
                                    bool *has_pex_out, char *pex_buf, size_t pex_cap) {
    uint16_t bits = 0;
    bool has = false;
    bool has_pex = false;
    if (pex_buf && pex_cap) pex_buf[0] = '\0';
    int64_t mval = 0;
    if (pex_json_int(frame, "params.mask", &mval) || pex_json_int(frame, "params.cm", &mval)) {
        bits |= (uint16_t)(mval & TOPIC_MASK_ALL);
        has = true;
    }
    const char *keys[2] = { "params.core", "params.topics" };
    for (int k = 0; k < 2; k++) {
        int n = pex_json_len(frame, keys[k]);
        if (n >= 0) {
            has = true;
            for (int i = 0; i < n && i < 32; i++) {
                char key[36], tname[40];
                snprintf(key, sizeof key, "%s.%d", keys[k], i);
                if (pex_json_str(frame, key, tname, sizeof tname)) {
                    bits |= topic_mask_name(tname, strlen(tname));
                }
            }
        } else {
            char single[40];
            if (pex_json_str(frame, keys[k], single, sizeof single)) {
                has = true;
                bits |= topic_mask_name(single, strlen(single));
            }
        }
    }
    const char *pp = strstr(frame, "\"pex\"");
    if (pp) {
        const char *ob = strchr(pp + 5, '{');
        if (ob) {
            int depth = 0;
            bool in_str = false;
            const char *q = ob;
            while (*q) {
                if (*q == '"' && (q == ob || q[-1] != '\\')) in_str = !in_str;
                else if (!in_str) {
                    if (*q == '{') depth++;
                    else if (*q == '}') { if (--depth == 0) { q++; break; } }
                }
                q++;
            }
            size_t plen = (size_t)(q - ob);
            if (depth == 0 && plen >= 2u && pex_buf && plen < pex_cap) {
                memcpy(pex_buf, ob, plen);
                pex_buf[plen] = '\0';
                has_pex = true;
                has = true;
            }
        }
    }
    *bits_out = (uint16_t)(bits & TOPIC_MASK_ALL);
    *has_spec_out = has;
    if (has_pex_out) *has_pex_out = has_pex;
}

static int id_in_use(uint16_t id) {
    int i;
    for (i = 0; i < NMAP; i++) {
        if (maps[i].used && maps[i].peer_id == id) return 1;
    }
    return 0;
}

static int map_room(void) {
    int i;
    for (i = 0; i < NMAP; i++) if (!maps[i].used) return 1;
    return 0;
}

static map_t *map_add(int si, int fd, uintptr_t epoch, long browser_id, int firmware,
                      peer_fwd_on_reply fn, void *user) {
    int i, guard;
    uint16_t id = 0;
    map_t *m = NULL;
    for (i = 0; i < NMAP; i++) {
        if (!maps[i].used) { m = &maps[i]; break; }
    }
    if (!m) return NULL;
    for (guard = 0; guard < NMAP + 2; guard++) {
        id = next_id++;
        if (next_id == 0) next_id = 1;
        if (!id_in_use(id)) break;
    }
    if (id_in_use(id)) return NULL;
    m->used = true;
    m->slot = (uint8_t)si;
    m->firmware = firmware ? 1 : 0;
    m->fd = fd;
    m->epoch = epoch;
    m->browser_id = browser_id;
    m->peer_id = id;
    m->t0 = mono();
    m->fn = fn;
    m->user = user;
    return m;
}

static map_t *map_find(int si, uint16_t peer_id) {
    int i;
    for (i = 0; i < NMAP; i++) {
        if (maps[i].used && maps[i].slot == (uint8_t)si && maps[i].peer_id == peer_id)
            return &maps[i];
    }
    return NULL;
}

static void push_fail(map_t *m, const char *name, const char *code, const char *msg) {
    char line[ERR_LINE];
    int n;
    if (!m) return;
    if (m->firmware) {
        if (!m->fn) return;
        n = snprintf(line, sizeof line,
                     "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                     m->browser_id, code, msg);
        if (n > 0 && n < ERR_LINE) err_push(-1, 0, m->fn, m->user, line);
        return;
    }
    n = snprintf(line, sizeof line,
                 "{\"node\":\"%s\",\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
                 name ? name : "", m->browser_id, code, msg);
    if (n > 0 && n < ERR_LINE) err_push(m->fd, m->epoch, m->fn, m->user, line);
}

static slot_t *find_name(const char *name) {
    int i;
    for (i = 0; i < NFWD; i++) {
        if (slots[i].used && strcasecmp(slots[i].name, name) == 0) return &slots[i];
    }
    return NULL;
}

static bool slot_busy(int si) {
    int i;
    if (pend_on && pend_si == si) return true;
    for (i = 0; i < NMAP; i++) {
        if (maps[i].used && maps[i].slot == (uint8_t)si) return true;
    }
    return false;
}

static void slot_close_idle(slot_t *s) {
    struct tcp_pcb *pcb = s->pcb;
    char name[64];
    snprintf(name, sizeof name, "%s", s->name);
    s->pcb = NULL;
    s->used = false;
    ESP_LOGI(TAG, "close idle peer %s", name);
    memset(s, 0, sizeof *s);
    if (!pcb) return;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    tcp_sent(pcb, NULL);
    if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb);
}

static slot_t *alloc_slot(void) {
    int i;
    slot_t *victim = NULL;
    for (i = 0; i < NFWD; i++) if (!slots[i].used) return &slots[i];
    for (i = 0; i < NFWD; i++) {
        if (slots[i].state != ST_UP || slot_busy(i)) continue;
        if (!victim || slots[i].last_used < victim->last_used) victim = &slots[i];
    }
    if (victim) slot_close_idle(victim);
    return victim;
}

static err_t slot_fail(slot_t *s, const char *why) {
    struct tcp_pcb *pcb;
    char name[64];
    int si, i;
    if (!s || !s->used) return ERR_OK;
    si = (int)(s - slots);
    snprintf(name, sizeof name, "%s", s->name);
    pcb = s->pcb;
    s->pcb = NULL;
    s->used = false;
    if (pend_on && pend_si == si) pend_on = 0;
    for (i = 0; i < NMAP; i++) {
        if (!maps[i].used || maps[i].slot != (uint8_t)si) continue;
        push_fail(&maps[i], name, "peer_connect", why);
        maps[i].used = false;
    }
    memset(s, 0, sizeof *s);
    ESP_LOGW(TAG, "%s: %s", name[0] ? name : "?", why);
    if (!pcb) return ERR_OK;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    tcp_sent(pcb, NULL);
    tcp_abort(pcb);
    return ERR_ABRT;
}

static int write_masked(slot_t *s, const char *line) {
    size_t n;
    size_t len;
    if (!s->pcb || !line) return 0;
    len = strlen(line);
    if (len > PEND) return 0;
    n = encode_client((const uint8_t *)line, len, wire, sizeof wire,
                      (uint32_t)mono() ^ 0xA5C3u);
    if (!n) return 0;
    if (tcp_write(s->pcb, wire, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) return 0;
    tcp_output(s->pcb);
    s->last_used = mono();
    return 1;
}

static void send_pending(slot_t *s) {
    map_t *m;
    int si;
    if (!pend_on || pend_si != (int)(s - slots)) return;
    si = pend_si;
    pend_on = 0;
    m = map_find(si, pend_peer);
    if (!write_masked(s, pend)) {
        if (m) {
            push_fail(m, s->name, "busy", "telemetry has the link");
            m->used = false;
        }
        return;
    }
    s->last_rpc = mono();
    if (m) m->t0 = mono();
}

static void deliver(slot_t *s);

static void frame_done(slot_t *s) {
    uint8_t op = s->opcode;
    s->in_pay = 0;
    s->ph_got = 0;
    s->ph_need = 0;
    if (op == 0x8) {
        s->bad = 1;
        return;
    }
    if (op == 0x1) deliver(s);
    s->pay_got = 0;
}

/* Server frames are unmasked. A mask bit or 64-bit length kills the slot.
 * Frames larger than RX are skipped cleanly (and logged) so a huge broadcast
 * event from a peer never tears down the TCP link. */
static void parse_feed(slot_t *s, const uint8_t *d, size_t n) {
    size_t i;
    for (i = 0; i < n && !s->bad; i++) {
        if (s->skip_rem) {
            size_t take = n - i;
            if (take > s->skip_rem) take = s->skip_rem;
            s->skip_rem -= (uint32_t)take;
            i += take - 1;
            if (s->skip_rem == 0 && s->opcode == 0x8) s->bad = 1;
            continue;
        }
        if (!s->in_pay) {
            if (s->ph_need == 0) s->ph_need = 2;
            s->ph[s->ph_got++] = d[i];
            if (s->ph_got < s->ph_need) continue;
            if (s->ph_need == 2) {
                uint8_t len7 = s->ph[1] & 0x7f;
                if (s->ph[1] & 0x80) { s->bad = 1; return; }
                s->opcode = s->ph[0] & 0x0f;
                if (len7 == 127) { s->bad = 1; return; }
                if (len7 == 126) { s->ph_need = 4; continue; }
                s->pay_len = len7;
            } else {
                s->pay_len = (uint16_t)((s->ph[2] << 8) | s->ph[3]);
            }
            s->ph_got = 0;
            s->ph_need = 0;
            s->pay_got = 0;
            if (s->pay_len > RX) {
                ESP_LOGW(TAG, "%s: skip oversize frame (%u > %u)",
                         s->name, (unsigned)s->pay_len, (unsigned)RX);
                s->skip_rem = s->pay_len;
                continue;
            }
            if (!s->pay_len) frame_done(s);
            else s->in_pay = 1;
            continue;
        }
        s->pay[s->pay_got++] = (char)d[i];
        if (s->pay_got >= s->pay_len) frame_done(s);
    }
}

static void take_bytes(slot_t *s, const uint8_t *d, size_t n) {
    size_t i = 0;
    if (s->state != ST_UP) {
        while (i < n && s->state != ST_UP && !s->bad) {
            if (s->hdr_len + 1 >= HDR) { s->bad = 1; return; }
            s->hdr[s->hdr_len++] = (char)d[i++];
            s->hdr[s->hdr_len] = 0;
            if (s->hdr_len >= 4 && memcmp(s->hdr + s->hdr_len - 4, "\r\n\r\n", 4) == 0) {
                if (!strstr(s->hdr, " 101 ")) { s->bad = 1; return; }
                s->state = ST_UP;
                s->hdr_len = 0;
                s->sent_mask_valid = false;
                send_upstream_sub(s);
                send_pending(s);
            }
        }
    }
    if (s->state == ST_UP && i < n && !s->bad) parse_feed(s, d + i, n - i);
}

static void deliver(slot_t *s) {
    char ignore[64];
    long peer_id = 0;
    int kind;
    int si = (int)(s - slots);
    map_t *m;
    s->pay[s->pay_got] = 0;
    if (peer_msg_node(s->pay, ignore, sizeof ignore) == 1) return;
    kind = peer_msg_kind(s->pay, &peer_id);

    if (kind == 2) {
        /* Class 2 originating-pipe async reply carrying "rid": route strictly to caller! */
        long rid = 0;
        if (pipe_json_extract_rid(s->pay, (size_t)s->pay_got, &rid) && rid > 0) {
            rid_map_t *rm = rid_map_find(si, (uint16_t)rid);
            if (!rm) return;
            const char *fk = first_key(s->pay);
            if (!fk) return;
            char pfx[80];
            int plen = snprintf(pfx, sizeof pfx, "{\"node\":\"%s\",", s->name);
            if (plen <= 0 || plen >= (int)sizeof pfx) return;
            size_t rlen = strlen(fk);
            size_t tlen = (size_t)plen + rlen;
            if (tlen >= MAX_LINE) return;
            fifo_hdr_t h;
            memset(&h, 0, sizeof h);
            h.len = (uint16_t)tlen;
            h.kind = 1; /* priority: async reply to originating caller */
            h.slot = (uint8_t)si;
            if (rm->fn) {
                h.dst_type = DST_CB;
                h.dst.cb.fn = rm->fn;
                h.dst.cb.user = rm->user;
            } else {
                h.dst_type = DST_WS_FD;
                h.dst.ws.fd = rm->fd;
                h.dst.ws.epoch = rm->epoch;
            }
            uint8_t *dst = fifo_push_raw(&h);
            if (!dst) return;
            memcpy(dst, pfx, (size_t)plen);
            memcpy(dst + plen, fk, rlen);
            return;
        }
        /* Class 3 unsolicited event: drop early if no client wants it. */
        const char *topic = NULL;
        size_t tlen_topic = 0;
        if (!pipe_json_extract_evt(s->pay, (size_t)s->pay_got, &topic, &tlen_topic)) return;
        uint16_t bit = topic_mask_bit_n(topic, tlen_topic);
        if (bit == TOPIC_BIT_TEL && !(s->want_mask & TOPIC_BIT_TEL)) return;
        if (bit) {
            if (!(s->want_mask & bit)) return;
        } else {
            bool any_pex = false;
            for (int i = 0; i < PEER_MAX_CSUBS; i++) {
                if (s->csubs[i].used && csub_allows_remote_pex(&s->csubs[i], topic, tlen_topic)) {
                    any_pex = true;
                    break;
                }
            }
            if (!any_pex) return;
        }
        const char *fk = first_key(s->pay);
        if (!fk) return;
        char pfx[80];
        int plen = snprintf(pfx, sizeof pfx, "{\"node\":\"%s\",", s->name);
        if (plen <= 0 || plen >= (int)sizeof pfx) return;
        size_t rlen = strlen(fk);
        size_t tlen = (size_t)plen + rlen;
        if (tlen >= MAX_LINE) return;
        fifo_hdr_t h;
        memset(&h, 0, sizeof h);
        h.len = (uint16_t)tlen;
        h.topic_bit = bit;
        h.kind = 2;
        h.dst_type = DST_BROADCAST;
        h.slot = (uint8_t)si;
        uint8_t *dst = fifo_push_raw(&h);
        if (!dst) return;
        memcpy(dst, pfx, (size_t)plen);
        memcpy(dst + plen, fk, rlen);
        return;
    }

    if (kind != 1) return;
    m = map_find(si, (uint16_t)peer_id);
    if (!m) return;
    if (m->firmware && !m->fn) {
        m->used = false;
        return;
    }

    char pfx[96];
    int plen = 0;
    const char *rest = NULL;
    size_t rlen = 0;
    if (m->firmware) {
        rest = after_leading_id(s->pay, NULL);
        if (rest) {
            plen = snprintf(pfx, sizeof pfx, "{\"id\":%ld", m->browser_id);
            rlen = strlen(rest);
        } else {
            plen = 0;
            rest = s->pay;
            rlen = strlen(s->pay);
        }
    } else {
        rest = after_leading_id(s->pay, NULL);
        if (!rest) {
            push_fail(m, s->name, "peer_connect", "bad reply");
            m->used = false;
            return;
        }
        plen = snprintf(pfx, sizeof pfx, "{\"node\":\"%s\",\"id\":%ld", s->name, m->browser_id);
        rlen = strlen(rest);
    }

    size_t tlen = (size_t)plen + rlen;
    if (plen < 0 || plen >= (int)sizeof pfx || tlen >= MAX_LINE) {
        push_fail(m, s->name, "peer_connect", "too large");
        m->used = false;
        return;
    }

    fifo_hdr_t h;
    memset(&h, 0, sizeof h);
    h.len = (uint16_t)tlen;
    h.kind = 1;
    h.slot = (uint8_t)si;
    if (m->fn) {
        h.dst_type = DST_CB;
        h.dst.cb.fn = m->fn;
        h.dst.cb.user = m->user;
    } else {
        h.dst_type = DST_WS_FD;
        h.dst.ws.fd = m->fd;
        h.dst.ws.epoch = m->epoch;
    }

    uint8_t *dst = fifo_push_raw(&h);
    if (!dst) {
        /* FIFO is packed with pending replies: fail fast instead of a 10 s hang! */
        push_fail(m, s->name, "peer_fwd_busy", "peer_fwd_busy");
        m->used = false;
        return;
    }
    if (plen) memcpy(dst, pfx, (size_t)plen);
    if (rlen) memcpy(dst + plen, rest, rlen);
    rid_map_record(si, m);
    m->used = false;
}

static err_t on_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    slot_t *s = arg;
    struct pbuf *q;
    (void)err;
    if (!s || !s->used) {
        if (p) pbuf_free(p);
        return ERR_OK;
    }
    if (!p) {
        err_t r = slot_fail(s, "connection failed");
        if (err_n || out_fifo_used) wake_poll_task();
        return r;
    }
    s->last_used = mono();
    for (q = p; q && !s->bad; q = q->next) {
        take_bytes(s, (const uint8_t *)q->payload, q->len);
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    if (s->used && s->bad) {
        err_t r = slot_fail(s, "connection failed");
        if (err_n || out_fifo_used) wake_poll_task();
        return r;
    }
    if (err_n || out_fifo_used) wake_poll_task();
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    slot_t *s = arg;
    (void)err;
    if (!s || !s->used) return;
    s->pcb = NULL;
    slot_fail(s, "connection failed");
    if (err_n || out_fifo_used) wake_poll_task();
}

static err_t on_poll(void *arg, struct tcp_pcb *tpcb) {
    slot_t *s = arg;
    (void)tpcb;
    if (!s || !s->used || s->state == ST_UP || s->state == 0) return ERR_OK;
    if (mono() - s->t0 >= DIAL_US) {
        err_t r = slot_fail(s, "connection failed");
        if (err_n || out_fifo_used) wake_poll_task();
        return r;
    }
    return ERR_OK;
}

static err_t on_connected(void *arg, struct tcp_pcb *tpcb, err_t err) {
    slot_t *s = arg;
    static char req[240];
    int n;
    if (!s || !s->used) return ERR_OK;
    if (err != ERR_OK) return slot_fail(s, "connection failed");
    s->state = ST_HS;
    tcp_recv(tpcb, on_recv);
    n = snprintf(req, sizeof req,
                 "GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n",
                 s->ip);
    if (n < 0 || n >= (int)sizeof req ||
        tcp_write(tpcb, req, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        return slot_fail(s, "connection failed");
    }
    tcp_output(tpcb);
    return ERR_OK;
}

static int dial(slot_t *s) {
    ip_addr_t dst;
    struct tcp_pcb *pcb;
    if (!ipaddr_aton(s->ip, &dst) || !IP_IS_V4(&dst)) return 0;
    pcb = tcp_new();
    if (!pcb) return 0;
    tcp_arg(pcb, s);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    tcp_poll(pcb, on_poll, 1);
    s->pcb = pcb;
    s->t0 = mono();
    s->state = ST_SYN;
    if (tcp_connect(pcb, &dst, s->port, on_connected) != ERR_OK) {
        s->pcb = NULL;
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        tcp_abort(pcb);
        return 0;
    }
    ESP_LOGI(TAG, "dial %s %s:%u", s->name, s->ip, (unsigned)s->port);
    return 1;
}

static void sync_browser(int fd, uintptr_t epoch, peer_fwd_on_reply fn, void *user,
                         const char *name, long id, const char *code, const char *msg) {
    reply_now(fd, epoch, fn, user, name, id, code, msg);
    if (fn) post_out();
    else out_drain();
}

/* Lock is not held. 1 = browser frame consumed, or firmware fn will run. */
static int submit(const char *name, const char *text, int browser, int fd, uintptr_t epoch,
                  long caller_id, peer_fwd_on_reply fn, void *user, const char **err) {
    char ip[16];
    uint16_t port = 80;
    int created = 0;
    int si;
    slot_t *s;
    map_t *m;
    const char *code = "error";
    const char *msg = "failed";

    core_lock();
    s = find_name(name);
    if (!s) {
        core_unlock();
        if (!mdns_adv_peer(name, ip, sizeof ip, &port)) {
            mdns_adv_browse_kick();
            code = "peer_connect";
            msg = "peer is not on this network";
            goto sync;
        }
        if (!port) port = 80;
        core_lock();
        s = find_name(name);
        if (!s) {
            if (pend_on) {
                core_unlock();
                code = "busy";
                msg = "peer is connecting";
                goto sync;
            }
            if (!map_room()) {
                core_unlock();
                code = "busy";
                msg = "too many calls in flight";
                goto sync;
            }
            s = alloc_slot();
            if (!s) {
                core_unlock();
                code = "busy";
                msg = "no free peer socket";
                goto sync;
            }
            memset(s, 0, sizeof *s);
            s->used = true;
            s->last_used = mono();
            s->last_rpc = s->last_used;
            snprintf(s->name, sizeof s->name, "%s", name);
            snprintf(s->ip, sizeof s->ip, "%s", ip);
            s->port = port;
            slot_import_saved_csubs(s);
            created = 1;
        }
    }
    if (!created && s->state != ST_UP) {
        core_unlock();
        code = "busy";
        msg = "peer is connecting";
        goto sync;
    }
    if (!map_room()) {
        if (created) s->used = false;
        core_unlock();
        code = "busy";
        msg = "too many calls in flight";
        goto sync;
    }
    si = (int)(s - slots);
    m = map_add(si, fd, epoch, caller_id, browser ? 0 : 1, fn, user);
    if (!m) {
        if (created) s->used = false;
        core_unlock();
        code = "busy";
        msg = "too many calls in flight";
        goto sync;
    }
    if ((browser ? peer_msg_forward(text, m->peer_id, scratch, sizeof scratch)
                 : rewrite_id(text, (long)m->peer_id, scratch, sizeof scratch)) < 0) {
        m->used = false;
        if (created) s->used = false;
        core_unlock();
        code = "bad_request";
        msg = "too large";
        goto sync;
    }
    if (s->state == ST_UP) {
        if (!write_masked(s, scratch)) {
            push_fail(m, s->name, "busy", "telemetry has the link");
            m->used = false;
        } else {
            s->last_rpc = mono();
            m->t0 = s->last_rpc;
        }
        core_unlock();
        if (browser && !fn) out_drain();
        else post_out();
        return 1;
    }
    memcpy(pend, scratch, strlen(scratch) + 1);
    pend_on = 1;
    pend_si = si;
    pend_peer = m->peer_id;
    s->last_rpc = mono();
    if (created && !dial(s)) slot_fail(s, "connection failed");
    core_unlock();
    if (browser && !fn) out_drain();
    else post_out();
    return 1;

sync:
    if (browser) {
        sync_browser(fd, epoch, fn, user, name, caller_id, code, msg);
        return 1;
    }
    if (err) *err = msg;
    return 0;
}

static void broadcast_peer_event(const csub_t *csubs, uint16_t topic_bit,
                                 const char *line, size_t len) {
    const char *topic = NULL;
    size_t tlen = 0;
    if (!topic_bit) {
        (void)pipe_json_extract_evt(line, len, &topic, &tlen);
    }
    /* 1. HTTP WS clients filtered by csubs */
    if (srv) {
        int fds[12];
        size_t nfd = 12;
        if (httpd_get_client_list(srv, &nfd, fds) == ESP_OK) {
            httpd_ws_frame_t frame;
            memset(&frame, 0, sizeof frame);
            frame.type = HTTPD_WS_TYPE_TEXT;
            frame.payload = (uint8_t *)line;
            frame.len = len;
            for (size_t i = 0; i < nfd; i++) {
                if (httpd_ws_get_fd_info(srv, fds[i]) != HTTPD_WS_CLIENT_WEBSOCKET) continue;
                uintptr_t ep = (uintptr_t)httpd_sess_get_ctx(srv, fds[i]);
                if (!csub_allows(csubs, PEER_CLI_WS, fds[i], ep, topic_bit, topic, tlen)) continue;
                httpd_ws_send_frame_async(srv, fds[i], &frame);
            }
        }
    }
    /* 2. Serial RPC ports filtered by csubs */
    for (int p = 0; p < 2; p++) {
        if (!serial_cli_port_rpc_active(p)) continue;
        if (!csub_allows(csubs, PEER_CLI_SERIAL, p, 0, topic_bit, topic, tlen)) continue;
        serial_cli_emit_event_port(p, line, len);
    }
    /* 3. BLE-WS centrals filtered by csubs */
    uint16_t bconns[4];
    int nb = ble_pex_ws_list_subs(bconns, 4);
    for (int i = 0; i < nb; i++) {
        if (!csub_allows(csubs, PEER_CLI_BLE, (int32_t)bconns[i], 0, topic_bit, topic, tlen)) continue;
        http_api_emit_ble_conn(bconns[i], line, len);
    }
}

static void out_drain(void) {
    core_lock();
    if (draining) {
        core_unlock();
        return;
    }
    draining = 1;
    for (;;) {
        if (err_n) {
            err_item_t *e = &errs[err_head];
            int fd = e->fd;
            uintptr_t epoch = e->epoch;
            peer_fwd_on_reply fn = e->fn;
            void *user = e->user;
            size_t len = (size_t)snprintf(sending, sizeof sending, "%s", e->line);
            err_head = (err_head + 1) % ERR_N;
            err_n--;
            core_unlock();
            if (fn) fn(sending, user);
            else send_ws_one(fd, epoch, sending, len);
            core_lock();
        } else if (out_fifo_used >= sizeof(fifo_hdr_t)) {
            fifo_hdr_t h;
            if (!fifo_pop(&h, sending, sizeof sending)) {
                continue;
            }
            csub_t csubs_snap[PEER_MAX_CSUBS];
            if (h.dst_type == DST_BROADCAST) {
                if (h.slot < NFWD && slots[h.slot].used) {
                    memcpy(csubs_snap, slots[h.slot].csubs, sizeof csubs_snap);
                } else {
                    memset(csubs_snap, 0, sizeof csubs_snap);
                }
            }
            core_unlock();
            if (h.dst_type == DST_CB && h.dst.cb.fn) {
                h.dst.cb.fn(sending, h.dst.cb.user);
            } else if (h.dst_type == DST_WS_FD) {
                send_ws_one(h.dst.ws.fd, h.dst.ws.epoch, sending, (size_t)h.len);
            } else if (h.dst_type == DST_BROADCAST) {
                broadcast_peer_event(csubs_snap, h.topic_bit, sending, (size_t)h.len);
            }
            core_lock();
        } else {
            out_posted = 0;
            draining = 0;
            core_unlock();
            return;
        }
    }
}

static void out_work(void *arg) {
    (void)arg;
    out_drain();
}

static void post_out(void) {
    int post = 0;
    int drain_here = 0;
    core_lock();
    if (err_n || out_fifo_used >= sizeof(fifo_hdr_t)) {
        if (srv) {
            if (!out_posted) {
                out_posted = 1;
                post = 1;
            }
        } else if (!draining) {
            drain_here = 1;
        }
    }
    core_unlock();
    if (drain_here) {
        out_drain();
        return;
    }
    if (!post) return;
    if (httpd_queue_work(srv, out_work, NULL) != ESP_OK) {
        core_lock();
        out_posted = 0;
        core_unlock();
    }
}

void peer_fwd_bind(httpd_handle_t server) { srv = server; }

static bool handle_peer_sub(const char *name, const char *op, const char *text,
                            uint8_t cli_type, int32_t cli_id, uintptr_t epoch,
                            long browser_id, peer_fwd_on_reply fn, void *user) {
    bool is_sub = (strcmp(op, "sys.sub") == 0);
    uint16_t bits = 0;
    bool has_spec = false;
    bool has_pex = false;
    char pex_buf[256];
    int add = 0;
    char mode_s[16] = "";
    parse_peer_topic_params(text, &bits, &has_spec, &has_pex, pex_buf, sizeof pex_buf);
    if (is_sub) {
        pex_json_bool(text, "params.add", &add);
        if (pex_json_str(text, "params.mode", mode_s, sizeof mode_s) && strcmp(mode_s, "add") == 0) {
            add = 1;
        }
    }

    uint16_t new_mask = 0u;
    core_lock();
    slot_t *s = find_name(name);
    if (s) {
        csub_t *cs = slot_csub_find_or_add(s, cli_type, cli_id, epoch);
        if (cs) {
            if (has_spec) {
                if (is_sub) {
                    cs->mask = add ? (uint16_t)((cs->mask | bits) & TOPIC_MASK_ALL)
                                   : (uint16_t)(bits & TOPIC_MASK_ALL);
                    if (has_pex) {
                        cs->allow_pex = (strcmp(pex_buf, "{}") != 0);
                        snprintf(cs->pex_json, sizeof cs->pex_json, "%s", pex_buf);
                    } else if (!add) {
                        cs->allow_pex = false;
                        cs->pex_json[0] = '\0';
                    }
                } else {
                    cs->mask = (uint16_t)(cs->mask & ~bits & TOPIC_MASK_ALL);
                    if (has_pex) {
                        cs->allow_pex = false;
                        cs->pex_json[0] = '\0';
                    }
                }
            }
            new_mask = cs->mask;
        }
        s->sent_mask_valid = false;
        send_upstream_sub(s);
    } else {
        saved_csub_t *sc = saved_csub_find_or_add(name, cli_type, cli_id, epoch);
        if (sc) {
            if (has_spec) {
                if (is_sub) {
                    sc->sub.mask = add ? (uint16_t)((sc->sub.mask | bits) & TOPIC_MASK_ALL)
                                       : (uint16_t)(bits & TOPIC_MASK_ALL);
                    if (has_pex) {
                        sc->sub.allow_pex = (strcmp(pex_buf, "{}") != 0);
                        snprintf(sc->sub.pex_json, sizeof sc->sub.pex_json, "%s", pex_buf);
                    } else if (!add) {
                        sc->sub.allow_pex = false;
                        sc->sub.pex_json[0] = '\0';
                    }
                } else {
                    sc->sub.mask = (uint16_t)(sc->sub.mask & ~bits & TOPIC_MASK_ALL);
                    if (has_pex) {
                        sc->sub.allow_pex = false;
                        sc->sub.pex_json[0] = '\0';
                    }
                }
            }
            new_mask = sc->sub.mask;
        }
    }
    core_unlock();

    char tbuf[192];
    char reply[384];
    topic_mask_format_json(new_mask, tbuf, sizeof tbuf);
    int n = snprintf(reply, sizeof reply,
                     "{\"node\":\"%s\",\"id\":%ld,\"ok\":true,\"result\":{\"mask\":%u,\"topics\":%s,\"core\":%s}}",
                     name, browser_id, (unsigned)new_mask, tbuf, tbuf);
    if (n > 0) {
        if (fn) fn(reply, user);
        else send_ws_one((int)cli_id, epoch, reply, (size_t)n);
    }
    return true;
}

static bool handle_common(const char *text, uint8_t cli_type, int32_t cli_id,
                          peer_fwd_on_reply fn, void *user) {
    char name[64];
    long browser_id = 0;
    uintptr_t epoch;
    int nr;
    int browser_fd = (cli_type == PEER_CLI_WS) ? (int)cli_id : -1;
    if (!text) return false;
    nr = peer_msg_node(text, name, sizeof name);
    if (nr == 0) return false;
    epoch = fn ? 0 : epoch_of(browser_fd);
    if (nr < 0) {
        sync_browser(browser_fd, epoch, fn, user, "", 0, "bad_request", "bad node");
        return true;
    }
    if (strcasecmp(name, mdns_adv_hostname()) == 0) return false;
    if (peer_msg_request_id(text, &browser_id) != 1) {
        sync_browser(browser_fd, epoch, fn, user, name, 0, "bad_request", "missing \"id\"");
        return true;
    }
    /* Intercept peer sys.sub / sys.unsub locally for upstream aggregation. */
    char op[32];
    if (pex_json_str(text, "op", op, sizeof op) &&
        (strcmp(op, "sys.sub") == 0 || strcmp(op, "sys.unsub") == 0)) {
        return handle_peer_sub(name, op, text, cli_type, cli_id, epoch, browser_id, fn, user);
    }
    if (!mdns_adv_peers_enabled()) {
        sync_browser(browser_fd, epoch, fn, user, name, browser_id, "peer_connect", "peer discovery is disabled");
        return true;
    }
    submit(name, text, 1, browser_fd, epoch, browser_id, fn, user, NULL);
    return true;
}

bool peer_fwd_handle(const char *text, int browser_fd) {
    return handle_common(text, PEER_CLI_WS, browser_fd, NULL, NULL);
}

bool peer_fwd_handle_cb(const char *text, peer_fwd_on_reply fn, void *user) {
    if (!fn) return false;
    return handle_common(text, PEER_CLI_BLE, (int32_t)(uintptr_t)user, fn, user);
}

bool peer_fwd_handle_client(const char *text, uint8_t cli_type, int32_t cli_id,
                            peer_fwd_on_reply fn, void *user) {
    if (cli_type != PEER_CLI_WS && !fn) return false;
    return handle_common(text, cli_type, cli_id, fn, user);
}

void peer_fwd_client_closed(uint8_t cli_type, int32_t cli_id) {
    core_lock();
    for (int i = 0; i < SAVED_CSUBS_N; i++) {
        if (saved_csubs[i].used &&
            saved_csubs[i].sub.cli_type == cli_type &&
            saved_csubs[i].sub.cli_id == cli_id) {
            saved_csubs[i].used = false;
        }
    }
    for (int si = 0; si < NFWD; si++) {
        slot_t *s = &slots[si];
        if (!s->used) continue;
        bool changed = false;
        for (int i = 0; i < PEER_MAX_CSUBS; i++) {
            if (s->csubs[i].used &&
                s->csubs[i].cli_type == cli_type &&
                s->csubs[i].cli_id == cli_id) {
                s->csubs[i].used = false;
                changed = true;
            }
        }
        if (changed && s->state == ST_UP) {
            send_upstream_sub(s);
        }
    }
    core_unlock();
}

bool peer_fwd_call(const char *name, const char *local_json, peer_fwd_on_reply fn, void *user,
                   const char **why) {
    char probe[64];
    long id = 0;
    const char *err = "bad node";
    int nr;
    if (why) *why = "bad node";
    if (!name || !local_json || !host_ok(name)) return false;
    if (strcasecmp(name, mdns_adv_hostname()) == 0) {
        if (why) *why = "that name is this board";
        return false;
    }
    if (!mdns_adv_peers_enabled()) {
        if (why) *why = "peer discovery is disabled";
        return false;
    }
    nr = peer_msg_node(local_json, probe, sizeof probe);
    if (nr != 0) return false;
    if (!after_leading_id(local_json, &id)) {
        if (why) *why = "missing \"id\"";
        return false;
    }
    if (!submit(name, local_json, 0, -1, 0, id, fn, user, &err)) {
        if (why) *why = err ? err : "connection failed";
        return false;
    }
    if (why) *why = NULL;
    return true;
}

void peer_fwd_poll(void) {
    int64_t now = mono();
    int ncli = http_api_client_count();
    int i;
    core_lock();
    for (i = 0; i < NFWD; i++) {
        slot_t *s = &slots[i];
        if (!s->used) continue;
        if (s->state != ST_UP) {
            if (s->state != 0 && now - s->t0 >= DIAL_US) slot_fail(s, "connection failed");
            continue;
        }
        /* Retry upstream sys.sub if previous TCP write failed. */
        if (!s->sent_mask_valid || s->sent_mask != s->want_mask) {
            send_upstream_sub(s);
        }
        /* Idle-close after 60 s with no RPCs and no connected clients holding interest. */
        if (!slot_busy(i) && (now - s->last_rpc) >= IDLE_US &&
            (ncli == 0 || !slot_has_interest(s))) {
            slot_close_idle(s);
        }
    }
    for (i = 0; i < NMAP; i++) {
        map_t *m = &maps[i];
        const char *name = "";
        if (!m->used) continue;
        if (m->slot < NFWD && slots[m->slot].used && slots[m->slot].state != ST_UP) continue;
        if (now - m->t0 < CALL_US) continue;
        if (m->slot < NFWD && slots[m->slot].used) name = slots[m->slot].name;
        push_fail(m, name, "peer_connect", "no reply");
        m->used = false;
    }
    core_unlock();
    post_out();
}

void peer_fwd_close_all(void) {
    int i;
    core_lock();
    for (i = 0; i < NFWD; i++) {
        if (slots[i].used) slot_fail(&slots[i], "peer discovery is disabled");
    }
    core_unlock();
    post_out();
}
