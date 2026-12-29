/* One outgoing websocket per peer mDNS name.
 *
 * The browser keeps the socket it opened to this board. A text frame whose
 * first key is `node` is for another board: `node` is removed, the id is
 * replaced with one this board owns, and the frame is written on a client
 * websocket to that peer. The peer runs it locally because the frame has
 * no `node`. Replies come back on that same socket; this board puts `node`
 * back and restores the browser's id. Unsolicited events are filtered per
 * client subscription mask (`csubs[]`) and tagged with `node`.
 *
 * `{"node":"<peer>","op":"sys.sub"|"sys.unsub"}` is intercepted locally:
 * each client's subscription mask for that peer slot is updated, answered
 * immediately, and the bitwise OR (`want_mask`) is pushed upstream to the
 * peer as a single fire-and-forget `{"id":0,"op":"sys.sub","params":{"mask":...}}`.
 *
 * A dial that is not up in 2500 ms is aborted. Idle slots with no active
 * subscription are closed after 60 s. Oversize incoming frames (> RX) are
 * skipped cleanly without tearing down the TCP connection.
 */
#include "net/peer_fwd.h"

#include "api/api.h"
#include "api/ops.h"
#include "api/pipe_sub.h"
#include "api/topic_mask.h"
#include "net/peer_fwd_msg.h"
#include "net/http.h"
#include "net/mdns.h"
#include "net/ws.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "pico/time.h"
#include "lwip/ip4_addr.h"
#include "lwip/tcp.h"

#define NFWD    2
#define NMAP    8
#define NRID    12
#define NCSUBS  6
#define RID_IDLE_MS 30000u
#define DIAL_MS 2500
#define IDLE_MS 60000u
#if PICO_RP2040
#define RX      2048
#else
#define RX      3584
#endif
#define PEND    1600
#define HDR     240

/* deliver() builds the tagged event/reply frame in api_scratch(). */
_Static_assert(WS_TX_MAX - 256 >= RX + 96, "api_scratch too small for peer_fwd tagged frame");

enum { ST_SYN = 1, ST_HS = 2, ST_UP = 3 };

typedef struct {
    bool         used;
    void        *conn;    /* HTTP WS slot, or NULL for callback transport */
    uint32_t     epoch;   /* HTTP WS slot epoch */
    api_reply_fn reply;   /* non-NULL for BLE-WS / Serial-WS */
    void        *ctx;
    uint16_t     mask;
    bool         allow_pex;
    char         pex_json[256];
} csub_t;

typedef struct {
    bool used;
    uint8_t state;
    uint8_t bad;
    char name[64];
    char ip[16];
    uint16_t port;
    struct tcp_pcb *pcb;
    uint32_t t0;
    uint32_t last_used;
    uint32_t last_rpc;
    uint16_t hdr_len;
    uint8_t ph[10];
    uint8_t ph_got;
    uint8_t ph_need;
    uint8_t opcode;
    uint8_t in_pay;
    uint8_t skip_pay;
    uint32_t pay_len;
    uint32_t pay_got;
    /* hdr + pend are only used before ST_UP; pay is only used in ST_UP
     * after send_pending() finishes, so sharing storage saves >4 KB of BSS. */
    union {
        struct {
            char hdr[HDR];
            char pend[PEND];
        } hs;
        char pay[RX + 1];
    } buf;
    bool pend_on;
    void *pend_conn;
    uint32_t pend_epoch;
    api_reply_fn pend_reply;
    void *pend_ctx;
    long pend_browser;
    uint16_t pend_peer;
    bool sent_sub;
    bool had_csub;
    uint16_t sent_mask;
    csub_t csubs[NCSUBS];
} slot_t;

typedef struct {
    bool used;
    uint8_t slot;
    void *conn;
    uint32_t epoch;
    api_reply_fn reply;
    void *ctx;
    long browser_id;
    uint16_t peer_id;
} map_t;

typedef struct {
    bool         used;
    uint8_t      slot;
    void        *conn;
    uint32_t     epoch;
    api_reply_fn reply;
    void        *ctx;
    long         browser_id;
    uint16_t     peer_id;
    uint32_t     last_ms;
} rid_map_t;

static slot_t slots[NFWD];
static map_t maps[NMAP];
static rid_map_t rid_maps[NRID];
static uint16_t next_id = 1;

static uint32_t mono_ms(void);

static void rid_map_record(int si, uint16_t peer_id, long browser_id,
                           void *conn, uint32_t epoch, api_reply_fn reply, void *ctx) {
    uint32_t now = mono_ms();
    int pick = -1;
    uint32_t oldest = 0;
    for (int i = 0; i < NRID; i++) {
        if (rid_maps[i].used && rid_maps[i].slot == si && rid_maps[i].peer_id == peer_id) {
            pick = i;
            break;
        }
        if (!rid_maps[i].used) { pick = i; break; }
        uint32_t age = (uint32_t)(now - rid_maps[i].last_ms);
        if (pick < 0 || age > oldest) { oldest = age; pick = i; }
    }
    if (pick < 0) return;
    rid_maps[pick].used = true;
    rid_maps[pick].slot = (uint8_t)si;
    rid_maps[pick].conn = conn;
    rid_maps[pick].epoch = epoch;
    rid_maps[pick].reply = reply;
    rid_maps[pick].ctx = ctx;
    rid_maps[pick].browser_id = browser_id;
    rid_maps[pick].peer_id = peer_id;
    rid_maps[pick].last_ms = now;
}

static rid_map_t *rid_map_find(int si, uint16_t peer_id) {
    uint32_t now = mono_ms();
    for (int i = 0; i < NRID; i++) {
        if (!rid_maps[i].used) continue;
        if ((uint32_t)(now - rid_maps[i].last_ms) > RID_IDLE_MS) {
            rid_maps[i].used = false;
            continue;
        }
        if (rid_maps[i].slot == si && rid_maps[i].peer_id == peer_id) {
            rid_maps[i].last_ms = now;
            return &rid_maps[i];
        }
    }
    return NULL;
}

static void rid_map_clear_slot(int si) {
    for (int i = 0; i < NRID; i++) {
        if (rid_maps[i].used && rid_maps[i].slot == si) rid_maps[i].used = false;
    }
}

/* Extract raw `"pex":{...}` value substring from params JSON if present. */
static bool extract_pex_obj(const char *params, char *out, size_t cap) {
    if (!params || !out || cap < 3u) return false;
    const char *p = strstr(params, "\"pex\"");
    if (!p) return false;
    p += 5;
    while (*p == ' ' || *p == '\t' || *p == ':') p++;
    if (*p != '{') return false;
    const char *start = p;
    int depth = 0;
    bool in_str = false;
    while (*p) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p += 2; continue; }
            if (*p == '"') in_str = false;
        } else {
            if (*p == '"') in_str = true;
            else if (*p == '{') depth++;
            else if (*p == '}') {
                depth--;
                if (depth == 0) { p++; break; }
            }
        }
        p++;
    }
    if (depth != 0) return false;
    size_t n = (size_t)(p - start);
    if (n >= cap) return false;
    memcpy(out, start, n);
    out[n] = '\0';
    return true;
}

/* Check if a remote peer event topic is allowed by a client's remote pex_json rule. */
static bool csub_allows_remote_pex(const csub_t *c, const char *topic, size_t tlen) {
    if (!c || !c->allow_pex || !topic || tlen == 0) return false;
    if (!c->pex_json[0] || strcmp(c->pex_json, "{}") == 0) return false;
    /* Exact topic quoted inside pex_json, or wildcard `"*"` / module prefix match. */
    char needle[48];
    if (tlen + 2u < sizeof needle) {
        needle[0] = '"';
        memcpy(needle + 1, topic, tlen);
        needle[tlen + 1] = '"';
        needle[tlen + 2] = '\0';
        if (strstr(c->pex_json, needle) != NULL) return true;
    }
    if (strstr(c->pex_json, "\"*\"") != NULL || strstr(c->pex_json, ":true") != NULL) return true;
    /* Match module prefix before '.' (e.g. "usb_meter" or "anker" in "profile.anker.*"). */
    const char *dot = (const char *)memchr(topic, '.', tlen);
    size_t plen = dot ? (size_t)(dot - topic) : tlen;
    if (plen + 3u < sizeof needle) {
        needle[0] = '"';
        memcpy(needle + 1, topic, plen);
        needle[plen + 1] = '"';
        needle[plen + 2] = '\0';
        if (strstr(c->pex_json, needle) != NULL) return true;
    }
    return false;
}

static uint32_t mono_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

static char s_peer_line[360];

static void reply_code(void *conn, uint32_t epoch, api_reply_fn reply, void *ctx,
                       const char *node, long id, const char *code, const char *msg) {
    if (!reply && !http_conn_live(conn, epoch)) return;
    snprintf(s_peer_line, sizeof s_peer_line,
             "{\"node\":\"%s\",\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
             node ? node : "", id, code, msg);
    if (reply) {
        reply(s_peer_line, ctx);
    } else {
        http_send_line(conn, s_peer_line);
    }
}

static int id_in_use(uint16_t id) {
    int i;
    for (i = 0; i < NMAP; i++) {
        if (maps[i].used && maps[i].peer_id == id) return 1;
    }
    return 0;
}

static map_t *map_add(int si, void *conn, uint32_t epoch,
                      api_reply_fn reply, void *ctx, long browser_id) {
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
    m->conn = conn;
    m->epoch = epoch;
    m->reply = reply;
    m->ctx = ctx;
    m->browser_id = browser_id;
    m->peer_id = id;
    return m;
}

static map_t *map_find(int si, uint16_t peer_id) {
    int i;
    for (i = 0; i < NMAP; i++) {
        if (maps[i].used && maps[i].slot == si && maps[i].peer_id == peer_id) return &maps[i];
    }
    return NULL;
}

static void fail_waiters(int si, const char *name, const char *why) {
    int i;
    for (i = 0; i < NMAP; i++) {
        map_t *m = &maps[i];
        if (!m->used || m->slot != si) continue;
        void *conn = m->conn;
        uint32_t epoch = m->epoch;
        api_reply_fn reply = m->reply;
        void *ctx = m->ctx;
        long bid = m->browser_id;
        m->used = false;
        reply_code(conn, epoch, reply, ctx, name, bid, "peer_connect", why);
    }
}

/* ---- per-client subscription tracking on a peer slot -------------------- */

static bool csub_prune(slot_t *s) {
    bool removed = false;
    for (int i = 0; i < NCSUBS; i++) {
        csub_t *c = &s->csubs[i];
        if (c->used && !c->reply && !http_conn_live(c->conn, c->epoch)) {
            memset(c, 0, sizeof *c);
            removed = true;
        }
    }
    return removed;
}

static csub_t *csub_find(slot_t *s, void *conn, uint32_t epoch,
                         api_reply_fn reply, void *ctx) {
    for (int i = 0; i < NCSUBS; i++) {
        csub_t *c = &s->csubs[i];
        if (!c->used) continue;
        if (reply) {
            if (c->reply == reply && c->ctx == ctx) return c;
        } else {
            if (!c->reply && c->conn == conn && c->epoch == epoch) return c;
        }
    }
    return NULL;
}

static void csub_set(slot_t *s, void *conn, uint32_t epoch,
                     api_reply_fn reply, void *ctx, uint16_t mask) {
    csub_prune(s);
    csub_t *c = csub_find(s, conn, epoch, reply, ctx);
    if (!c) {
        for (int i = 0; i < NCSUBS; i++) {
            if (!s->csubs[i].used) { c = &s->csubs[i]; break; }
        }
    }
    if (!c) return;
    c->used = true;
    c->conn = conn;
    c->epoch = epoch;
    c->reply = reply;
    c->ctx = ctx;
    c->mask = (uint16_t)(mask & TOPIC_MASK_ALL);
    s->had_csub = true;
}

static uint16_t slot_want_mask(slot_t *s, bool *has_any, bool *has_nonzero) {
    csub_prune(s);
    uint16_t agg = 0;
    int n_any = 0, n_nz = 0;
    for (int i = 0; i < NCSUBS; i++) {
        if (!s->csubs[i].used) continue;
        n_any++;
        if (s->csubs[i].mask || s->csubs[i].allow_pex) n_nz++;
        agg |= s->csubs[i].mask;
    }
    if (has_any) *has_any = (n_any > 0);
    if (has_nonzero) *has_nonzero = (n_nz > 0);
    return agg;
}

static void pcb_quiet(struct tcp_pcb *pcb) {
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    tcp_sent(pcb, NULL);
}

static err_t close_out(slot_t *s, struct tcp_pcb *caller, const char *why) {
    struct tcp_pcb *pcb;
    char name[64];
    int si;
    err_t ret = ERR_OK;
    if (!s || !s->used) return ERR_OK;
    si = (int)(s - slots);
    snprintf(name, sizeof name, "%s", s->name);
    pcb = s->pcb;
    s->pcb = NULL;
    s->used = false;
    fail_waiters(si, name, why);
    rid_map_clear_slot(si);
    memset(s, 0, sizeof *s);
    printf("peer fwd %s: %s\n", name[0] ? name : "?", why);
    if (!pcb) return ERR_OK;
    pcb_quiet(pcb);
    if (tcp_close(pcb) != ERR_OK) {
        tcp_abort(pcb);
        if (pcb == caller) ret = ERR_ABRT;
    }
    return ret;
}

static int write_masked(slot_t *s, const char *line) {
    static uint8_t frame[PEND + 8];
    size_t n;
    size_t len = strlen(line);
    if (!s->pcb || len > PEND) return 0;
    n = ws_encode_client_text((const uint8_t *)line, len, frame, sizeof frame,
                              mono_ms() ^ 0xA5C3u);
    if (!n) return 0;
    if (tcp_write(s->pcb, frame, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) return 0;
    tcp_output(s->pcb);
    s->last_used = mono_ms();
    return 1;
}

static bool slot_merge_pex_json(const slot_t *s, char *out, size_t cap) {
    if (!s || !out || cap < 3u) return false;
    size_t pos = 0;
    out[pos++] = '{';
    bool any = false;
    for (int i = 0; i < NCSUBS; i++) {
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

static void slot_sync_upstream_sub(slot_t *s) {
    if (!s || !s->used || s->state != ST_UP) return;
    uint16_t want = slot_want_mask(s, NULL, NULL);
    char pex_merged[384];
    bool has_pex = slot_merge_pex_json(s, pex_merged, sizeof pex_merged);
    if (s->sent_sub && want == s->sent_mask && !has_pex) return;
    char cmd[512];
    snprintf(cmd, sizeof cmd,
             "{\"id\":0,\"op\":\"sys.sub\",\"params\":{\"mask\":%u,\"pex\":%s}}",
             (unsigned)want, has_pex ? pex_merged : "{}");
    if (write_masked(s, cmd)) {
        s->sent_mask = want;
        s->sent_sub = true;
    }
}

typedef struct {
    slot_t     *s;
    uint16_t    bit;
    const char *topic;
    size_t      tlen;
} peer_filter_ctx_t;

static bool peer_http_filter(void *conn, uint32_t epoch, uint16_t conn_sub_mask, void *user) {
    (void)conn_sub_mask;
    peer_filter_ctx_t *f = (peer_filter_ctx_t *)user;
    csub_t *c = csub_find(f->s, conn, epoch, NULL, NULL);
    if (!c) return false; /* Default-deny: unsubscribed clients never receive peer events */
    if (f->bit) return (c->mask & f->bit) != 0;
    return csub_allows_remote_pex(c, f->topic, f->tlen);
}

static void deliver(slot_t *s) {
    char *tagged = api_scratch();
    size_t tagged_cap = api_scratch_size();
    long peer_id = 0;
    int kind;
    map_t *m;
    int si = (int)(s - slots);
    s->buf.pay[s->pay_got] = 0;
    /* A leading node on the way back would be a second hop. Drop it. */
    {
        char ignore[64];
        if (peer_msg_node(s->buf.pay, ignore, sizeof ignore) == 1) return;
    }
    kind = peer_msg_kind(s->buf.pay, &peer_id);
    if (kind == 2) {
        /* Class 2 originating-pipe async reply carrying "rid": route strictly to caller! */
        long rid = 0;
        if (pipe_json_extract_rid(s->buf.pay, s->pay_got, &rid) && rid > 0) {
            rid_map_t *rm = rid_map_find(si, (uint16_t)rid);
            if (!rm) return;
            if (peer_msg_tag(s->buf.pay, s->name, 0, 0, tagged, tagged_cap) > 0) {
                if (rm->reply) {
                    rm->reply(tagged, rm->ctx);
                } else if (http_conn_live(rm->conn, rm->epoch)) {
                    http_send_line(rm->conn, tagged);
                }
            }
            return;
        }
        const char *topic = NULL;
        size_t tlen = 0;
        if (!pipe_json_extract_evt(s->buf.pay, s->pay_got, &topic, &tlen)) return;
        uint16_t bit = topic_mask_bit_n(topic, tlen);
        if (bit == TOPIC_BIT_TEL) return;
        csub_prune(s);
        if (peer_msg_tag(s->buf.pay, s->name, 0, 0, tagged, tagged_cap) < 0) return;

        peer_filter_ctx_t fctx = { .s = s, .bit = bit, .topic = topic, .tlen = tlen };
        http_broadcast_filtered(tagged, peer_http_filter, &fctx);

        for (int i = 0; i < NCSUBS; i++) {
            csub_t *c = &s->csubs[i];
            if (!c->used || !c->reply) continue;
            bool ok = bit ? ((c->mask & bit) != 0) : csub_allows_remote_pex(c, topic, tlen);
            if (ok) {
                c->reply(tagged, c->ctx);
            }
        }
        return;
    }
    if (kind != 1) return;
    m = map_find(si, (uint16_t)peer_id);
    if (!m) return;
    {
        void *conn = m->conn;
        uint32_t epoch = m->epoch;
        api_reply_fn reply = m->reply;
        void *ctx = m->ctx;
        long bid = m->browser_id;
        rid_map_record(si, m->peer_id, bid, conn, epoch, reply, ctx);
        m->used = false;
        if (peer_msg_tag(s->buf.pay, s->name, bid, 1, tagged, tagged_cap) > 0) {
            if (reply) {
                reply(tagged, ctx);
            } else if (http_conn_live(conn, epoch)) {
                http_send_line(conn, tagged);
            }
        }
    }
}

static void frame_done(slot_t *s) {
    uint8_t op = s->opcode;
    uint8_t skipped = s->skip_pay;
    s->in_pay = 0;
    s->skip_pay = 0;
    s->ph_got = 0;
    s->ph_need = 0;
    if (op == 0x8) {
        s->bad = 1;
        return;
    }
    if (op == 0x1 && !skipped) deliver(s);
    s->pay_got = 0;
}

static void parse_feed(slot_t *s, const uint8_t *d, size_t n) {
    size_t i = 0;
    while (i < n && !s->bad) {
        if (!s->in_pay) {
            if (s->ph_need == 0) s->ph_need = 2;
            s->ph[s->ph_got++] = d[i++];
            if (s->ph_got < s->ph_need) continue;
            if (s->ph_need == 2) {
                uint8_t len7 = s->ph[1] & 0x7f;
                if (s->ph[1] & 0x80) { s->bad = 1; return; }
                s->opcode = s->ph[0] & 0x0f;
                if (len7 == 126) { s->ph_need = 4; continue; }
                if (len7 == 127) { s->ph_need = 10; continue; }
                s->pay_len = len7;
            } else if (s->ph_need == 4) {
                s->pay_len = ((uint32_t)s->ph[2] << 8) | s->ph[3];
            } else {
                if (s->ph[2] || s->ph[3] || s->ph[4] || s->ph[5]) {
                    s->bad = 1;
                    return;
                }
                s->pay_len = ((uint32_t)s->ph[6] << 24) |
                             ((uint32_t)s->ph[7] << 16) |
                             ((uint32_t)s->ph[8] << 8)  |
                             (uint32_t)s->ph[9];
            }
            s->ph_got = 0;
            s->ph_need = 0;
            s->pay_got = 0;
            if (s->pay_len > RX) {
                printf("peer fwd %s: dropping oversize frame (%lu > %u bytes)\n",
                       s->name, (unsigned long)s->pay_len, (unsigned)RX);
                s->skip_pay = 1;
            } else {
                s->skip_pay = 0;
            }
            if (!s->pay_len) frame_done(s);
            else s->in_pay = 1;
            continue;
        }
        uint32_t rem = s->pay_len - s->pay_got;
        size_t avail = n - i;
        size_t take = avail < rem ? avail : (size_t)rem;
        if (!s->skip_pay) {
            memcpy(s->buf.pay + s->pay_got, d + i, take);
        }
        s->pay_got += (uint32_t)take;
        i += take;
        if (s->pay_got >= s->pay_len) frame_done(s);
    }
}

static void send_pending(slot_t *s) {
    if (!s->pend_on) return;
    if (!write_masked(s, s->buf.hs.pend)) {
        map_t *m = map_find((int)(s - slots), s->pend_peer);
        if (m) m->used = false;
        reply_code(s->pend_conn, s->pend_epoch, s->pend_reply, s->pend_ctx,
                   s->name, s->pend_browser, "busy", "telemetry has the link");
    }
    s->pend_on = false;
}

static void take_bytes(slot_t *s, const uint8_t *d, size_t n) {
    size_t i = 0;
    if (s->state != ST_UP) {
        while (i < n && s->state != ST_UP && !s->bad) {
            if (s->hdr_len + 1 >= HDR) { s->bad = 1; return; }
            s->buf.hs.hdr[s->hdr_len++] = (char)d[i++];
            s->buf.hs.hdr[s->hdr_len] = 0;
            if (s->hdr_len >= 4 && memcmp(s->buf.hs.hdr + s->hdr_len - 4, "\r\n\r\n", 4) == 0) {
                if (!strstr(s->buf.hs.hdr, " 101 ")) { s->bad = 1; return; }
                s->state = ST_UP;
                s->last_used = mono_ms();
                s->last_rpc = s->last_used;
                s->hdr_len = 0;
                send_pending(s);
                slot_sync_upstream_sub(s);
            }
        }
    }
    if (s->state == ST_UP && i < n && !s->bad) parse_feed(s, d + i, n - i);
}

static err_t on_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    slot_t *s = arg;
    struct pbuf *q;
    (void)err;
    if (!s || !s->used) {
        if (p) pbuf_free(p);
        return ERR_OK;
    }
    if (!p) return close_out(s, tpcb, "connection failed");
    s->last_used = mono_ms();
    for (q = p; q && !s->bad; q = q->next) {
        take_bytes(s, (const uint8_t *)q->payload, q->len);
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    if (s->used && s->bad) return close_out(s, tpcb, "connection failed");
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    slot_t *s = arg;
    (void)err;
    if (!s || !s->used) return;
    s->pcb = NULL;
    close_out(s, NULL, "connection failed");
}

static err_t on_poll(void *arg, struct tcp_pcb *tpcb) {
    slot_t *s = arg;
    if (!s || !s->used) return ERR_OK;
    if (s->state != ST_UP && (int32_t)(mono_ms() - s->t0) >= DIAL_MS) {
        return close_out(s, tpcb, "connection failed");
    }
    return ERR_OK;
}

static err_t on_connected(void *arg, struct tcp_pcb *tpcb, err_t err) {
    slot_t *s = arg;
    char req[220];
    int n;
    if (!s || !s->used) return ERR_OK;
    if (err != ERR_OK) {
        s->pcb = NULL;
        close_out(s, NULL, "connection failed");
        return ERR_OK;
    }
    s->state = ST_HS;
    tcp_recv(tpcb, on_recv);
    n = snprintf(req, sizeof req,
                 "GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                 "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n",
                 s->ip);
    if (n < 0 || n >= (int)sizeof req ||
        tcp_write(tpcb, req, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) {
        return close_out(s, tpcb, "connection failed");
    }
    tcp_output(tpcb);
    return ERR_OK;
}

static slot_t *find_name(const char *name) {
    int i;
    for (i = 0; i < NFWD; i++) {
        if (slots[i].used && strcasecmp(slots[i].name, name) == 0) return &slots[i];
    }
    return NULL;
}

static bool slot_has_inflight(int si) {
    int i;
    for (i = 0; i < NMAP; i++) {
        if (maps[i].used && maps[i].slot == si) return true;
    }
    return false;
}

static slot_t *alloc_slot(void) {
    int i;
    for (i = 0; i < NFWD; i++) {
        if (!slots[i].used) return &slots[i];
    }
    /* Evict the least-recently-used ST_UP slot with zero in-flight requests so
     * a 2-slot board can talk to 3+ LAN peers without returning "no free peer
     * socket". Prefer slots without active subscriptions first. */
    slot_t *victim = NULL;
    uint32_t now = mono_ms();
    uint32_t oldest_age = 0;
    bool victim_has_sub = true;
    for (i = 0; i < NFWD; i++) {
        slot_t *s = &slots[i];
        if (s->state != ST_UP || s->pend_on || slot_has_inflight(i)) continue;
        bool has_nz = false;
        (void)slot_want_mask(s, NULL, &has_nz);
        uint32_t age = now - s->last_used;
        if (!victim || (victim_has_sub && !has_nz) ||
            (victim_has_sub == has_nz && age > oldest_age)) {
            victim = s;
            oldest_age = age;
            victim_has_sub = has_nz;
        }
    }
    if (victim) {
        close_out(victim, NULL, "evicted (LRU)");
        return victim;
    }
    return NULL;
}

static int dial(slot_t *s) {
    ip4_addr_t addr;
    struct tcp_pcb *pcb;
    if (!ip4addr_aton(s->ip, &addr)) return 0;
    pcb = tcp_new();
    if (!pcb) return 0;
    tcp_arg(pcb, s);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    tcp_poll(pcb, on_poll, 1);
    s->pcb = pcb;
    s->t0 = mono_ms();
    s->last_used = s->t0;
    s->last_rpc = s->t0;
    s->state = ST_SYN;
    if (tcp_connect(pcb, &addr, s->port, on_connected) != ERR_OK) {
        s->pcb = NULL;
        pcb_quiet(pcb);
        tcp_abort(pcb);
        return 0;
    }
    return 1;
}

static void queue_or_send(slot_t *s, map_t *m, const char *fwd) {
    s->last_rpc = mono_ms();
    if (s->state == ST_UP) {
        if (!write_masked(s, fwd)) {
            void *conn = m->conn;
            uint32_t epoch = m->epoch;
            api_reply_fn reply = m->reply;
            void *ctx = m->ctx;
            long bid = m->browser_id;
            m->used = false;
            reply_code(conn, epoch, reply, ctx, s->name, bid, "busy", "telemetry has the link");
        }
        return;
    }
    if (s->pend_on) {
        void *conn = m->conn;
        uint32_t epoch = m->epoch;
        api_reply_fn reply = m->reply;
        void *ctx = m->ctx;
        long bid = m->browser_id;
        m->used = false;
        reply_code(conn, epoch, reply, ctx, s->name, bid, "busy", "peer is connecting");
        return;
    }
    snprintf(s->buf.hs.pend, sizeof s->buf.hs.pend, "%s", fwd);
    s->pend_on = true;
    s->pend_conn = m->conn;
    s->pend_epoch = m->epoch;
    s->pend_reply = m->reply;
    s->pend_ctx = m->ctx;
    s->pend_browser = m->browser_id;
    s->pend_peer = m->peer_id;
}

static void handle_peer_sub(const char *text, const char *name, long browser_id,
                            bool is_unsub, void *conn, uint32_t epoch,
                            api_reply_fn reply, void *ctx) {
    slot_t *s = find_name(name);
    csub_t *cs = s ? csub_find(s, conn, epoch, reply, ctx) : NULL;
    const char *params = api_json_params(text);
    pipe_sub_t ps;
    pipe_sub_reset(&ps);
    ps.core_mask = cs ? cs->mask : 0u;

    if (!pipe_sub_apply_json(&ps, params, is_unsub)) {
        reply_code(conn, epoch, reply, ctx, name, browser_id,
                   "bad_request", "invalid subscription params");
        return;
    }
    uint16_t next = ps.core_mask;
    char pex_obj[256] = "";
    bool has_pex_obj = extract_pex_obj(params, pex_obj, sizeof pex_obj);
    bool allow_pex = has_pex_obj ? (strcmp(pex_obj, "{}") != 0 && !is_unsub)
                                 : (cs ? cs->allow_pex : false);

    if (!s && (next != 0 || allow_pex)) {
        char ip[16];
        uint16_t port = 80;
        if (!mdns_browse_enabled()) {
            reply_code(conn, epoch, reply, ctx, name, browser_id,
                       "peer_connect", "peer discovery is disabled");
            return;
        }
        if (!mdns_peer_endpoint(name, ip, sizeof ip, &port)) {
            mdns_browse_kick();
            reply_code(conn, epoch, reply, ctx, name, browser_id,
                       "peer_connect", "peer is not on this network");
            return;
        }
        s = alloc_slot();
        if (!s) {
            reply_code(conn, epoch, reply, ctx, name, browser_id,
                       "peer_connect", "no free peer socket");
            return;
        }
        memset(s, 0, sizeof *s);
        s->used = true;
        snprintf(s->name, sizeof s->name, "%s", name);
        snprintf(s->ip, sizeof s->ip, "%s", ip);
        s->port = port ? port : 80;
        csub_set(s, conn, epoch, reply, ctx, next);
        cs = csub_find(s, conn, epoch, reply, ctx);
        if (cs) {
            cs->allow_pex = allow_pex;
            if (has_pex_obj) snprintf(cs->pex_json, sizeof cs->pex_json, "%s", pex_obj);
        }
        if (!dial(s)) {
            close_out(s, NULL, "connection failed");
            reply_code(conn, epoch, reply, ctx, name, browser_id,
                       "peer_connect", "connection failed");
            return;
        }
    } else if (s) {
        csub_set(s, conn, epoch, reply, ctx, next);
        cs = csub_find(s, conn, epoch, reply, ctx);
        if (cs) {
            cs->allow_pex = allow_pex;
            if (has_pex_obj) snprintf(cs->pex_json, sizeof cs->pex_json, "%s", pex_obj);
            else if (is_unsub) { cs->allow_pex = false; cs->pex_json[0] = '\0'; }
        }
        s->last_rpc = mono_ms();
        slot_sync_upstream_sub(s);
    }

    char topics[160];
    topic_mask_format_json(next, topics, sizeof topics);
    snprintf(s_peer_line, sizeof s_peer_line,
             "{\"node\":\"%s\",\"id\":%ld,\"ok\":true,\"result\":{\"proto\":2,\"mask\":%u,\"topics\":%s,\"core\":%s}}",
             name, browser_id, (unsigned)next, topics, topics);
    if (reply) {
        reply(s_peer_line, ctx);
    } else if (http_conn_live(conn, epoch)) {
        http_send_line(conn, s_peer_line);
    }
}

static bool handle_common(const char *text, void *conn, api_reply_fn reply, void *ctx) {
    char name[64];
    char ip[16];
    char op[48];
    char *fwd = api_scratch();
    size_t fwd_cap = api_scratch_size();
    if (fwd_cap > PEND) fwd_cap = PEND;
    long browser_id = 0;
    uint32_t epoch;
    uint16_t port = 80;
    int nr;
    int si;
    slot_t *s;
    map_t *m;

    nr = peer_msg_node(text, name, sizeof name);
    if (nr == 0) return false;
    epoch = reply ? 0u : http_conn_epoch(conn);
    if (nr < 0) {
        reply_code(conn, epoch, reply, ctx, "", 0, "bad_request", "bad node");
        return true;
    }
    if (strcasecmp(name, mdns_hostname()) == 0) return false;
    if (peer_msg_request_id(text, &browser_id) != 1) {
        reply_code(conn, epoch, reply, ctx, name, 0, "bad_request", "missing \"id\"");
        return true;
    }

    /* Intercept per-peer sys.sub / sys.unsub locally so multiple clients share
     * one upstream subscription mask without overwriting each other. */
    if (api_json_str(text, "op", op, sizeof op)) {
        if (strcmp(op, "sys.sub") == 0) {
            handle_peer_sub(text, name, browser_id, false, conn, epoch, reply, ctx);
            return true;
        }
        if (strcmp(op, "sys.unsub") == 0) {
            handle_peer_sub(text, name, browser_id, true, conn, epoch, reply, ctx);
            return true;
        }
    }

    if (!mdns_browse_enabled()) {
        reply_code(conn, epoch, reply, ctx, name, browser_id, "peer_connect", "peer discovery is disabled");
        return true;
    }
    s = find_name(name);
    if (!s) {
        if (!mdns_peer_endpoint(name, ip, sizeof ip, &port)) {
            mdns_browse_kick();
            reply_code(conn, epoch, reply, ctx, name, browser_id, "peer_connect", "peer is not on this network");
            return true;
        }
        s = alloc_slot();
        if (!s) {
            reply_code(conn, epoch, reply, ctx, name, browser_id, "peer_connect", "no free peer socket");
            return true;
        }
        memset(s, 0, sizeof *s);
        s->used = true;
        snprintf(s->name, sizeof s->name, "%s", name);
        snprintf(s->ip, sizeof s->ip, "%s", ip);
        s->port = port ? port : 80;
        si = (int)(s - slots);
        m = map_add(si, conn, epoch, reply, ctx, browser_id);
        if (!m || peer_msg_forward(text, m ? m->peer_id : 0, fwd, fwd_cap) < 0) {
            if (m) m->used = false;
            s->used = false;
            reply_code(conn, epoch, reply, ctx, name, browser_id, "peer_connect", "no free peer socket");
            return true;
        }
        queue_or_send(s, m, fwd);
        if (!dial(s)) close_out(s, NULL, "connection failed");
        return true;
    }
    si = (int)(s - slots);
    m = map_add(si, conn, epoch, reply, ctx, browser_id);
    if (!m || peer_msg_forward(text, m->peer_id, fwd, fwd_cap) < 0) {
        if (m) m->used = false;
        reply_code(conn, epoch, reply, ctx, name, browser_id, "peer_connect", "no free peer socket");
        return true;
    }
    queue_or_send(s, m, fwd);
    return true;
}

bool peer_fwd_handle(const char *text, void *conn) {
    return handle_common(text, conn, NULL, NULL);
}

#if defined(CONFIG_NET_HTTP_SERVER) && CONFIG_NET_HTTP_SERVER && defined(CONFIG_NET_MDNS) && CONFIG_NET_MDNS
bool peer_fwd_handle_cb(const char *text, api_reply_fn reply, void *ctx) {
    if (!reply) return false;
    return handle_common(text, NULL, reply, ctx);
}
#endif

void peer_fwd_client_gone(void *conn, uint32_t epoch) {
    if (!conn) return;
    for (int i = 0; i < NFWD; i++) {
        slot_t *s = &slots[i];
        if (!s->used) continue;
        csub_t *c = csub_find(s, conn, epoch, NULL, NULL);
        if (c) {
            memset(c, 0, sizeof *c);
            slot_sync_upstream_sub(s);
        }
    }
}

void peer_fwd_client_gone_cb(api_reply_fn reply, void *ctx) {
    if (!reply) return;
    for (int i = 0; i < NFWD; i++) {
        slot_t *s = &slots[i];
        if (!s->used) continue;
        csub_t *c = csub_find(s, NULL, 0, reply, ctx);
        if (c) {
            memset(c, 0, sizeof *c);
            slot_sync_upstream_sub(s);
        }
    }
}

void peer_fwd_poll(void) {
    int i;
    uint32_t now = mono_ms();
    for (i = 0; i < NFWD; i++) {
        slot_t *s = &slots[i];
        if (!s->used) continue;
        if (s->state != ST_UP) {
            if ((int32_t)(now - s->t0) >= DIAL_MS) {
                close_out(s, NULL, "connection failed");
            }
            continue;
        }
        if (csub_prune(s)) {
            slot_sync_upstream_sub(s);
        }
        bool has_any = false, has_nz = false;
        (void)slot_want_mask(s, &has_any, &has_nz);
        bool inflight = s->pend_on || slot_has_inflight(i);
        if (inflight) continue;
        /* Close abandoned peer sockets once all subscribed clients leave (no
         * HTTP WS clients remain) or after IDLE_MS without RPCs or active subs. */
        if (s->had_csub && !has_any && http_client_count() == 0) {
            close_out(s, NULL, "clients disconnected");
            continue;
        }
        if (!has_nz && (uint32_t)(now - s->last_rpc) >= IDLE_MS) {
            close_out(s, NULL, "idle timeout");
        }
    }
}

void peer_fwd_close_all(void) {
    int i;
    for (i = 0; i < NFWD; i++) {
        if (slots[i].used) close_out(&slots[i], NULL, "peer discovery is disabled");
    }
}
