/* Browse _btgw._tcp on each up interface, one lwIP search slot at a time.
 * The callback only updates the table. mdns_browse_poll, from the main loop,
 * rotates the interface every two seconds and is the only place that tells
 * clients about a peer. A repeated answer for the same name and address set
 * refreshes the timeout and sends nothing. A peer that is not refreshed
 * within 15 seconds, or whose last address has aged out, drops out. */
#include "net/mdns.h"

#if CONFIG_NET_MDNS

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "api/api.h"
#include "config/config.h"
#if CONFIG_NET_HTTP_SERVER
#include "net/peer_fwd.h"
#endif
#include "lwip/apps/mdns.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/prot/dns.h"
#include "pico/time.h"

#define PEERS 8
#define ADDRS 4
#define DROP_MS 15000u
#define MDNS_PEERS_PATH "cfg/peers.json"

typedef struct {
    bool used;
    char ip[16];
    uint32_t seen;
} addr_t;

typedef struct {
    bool used;
    bool told;             /* an up has been sent; a later loss sends down */
    bool down_pending;     /* goodbye or "this is us": emit down, then free */
    char name[64];
    addr_t addr[ADDRS];
    uint16_t port;
    char board[16];
    int assets;
    uint32_t seen;
    char published[128];   /* sorted address set, port, board, assets */
} peer_t;

static peer_t peers[PEERS];
static u8_t req_id;
static bool req_on;
static int rot;
static uint32_t next_ms;
static bool flushing;
static bool browse_enabled = true;
static bool browse_dirty;

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static bool ours(const char *ip) {
    struct netif *nif;
    if (!ip || !ip[0]) return false;
    NETIF_FOREACH(nif) {
        if (!ip4_addr_isany(netif_ip4_addr(nif)) && strcmp(ip, ip4addr_ntoa(netif_ip4_addr(nif))) == 0)
            return true;
    }
    return false;
}

/* Wi-Fi and Ethernet sit on one LAN and both answer _btgw._tcp. The answer
 * to that browse is a PTR with no address. Our hostname and no address, or
 * any address this device holds, is us. Another machine that has taken the
 * hostname keeps a foreign address and stays in the table. */
static bool our_name(const char *name) {
    const char *h = mdns_hostname();
    return name && name[0] && h && h[0] && strcasecmp(name, h) == 0;
}

static int addr_count(const peer_t *s) {
    int n = 0;
    for (int i = 0; i < ADDRS; i++) { if (s->addr[i].used) { n++; } }
    return n;
}

static const char *primary_ip(const peer_t *s) {
    const addr_t *best = NULL;
    for (int i = 0; i < ADDRS; i++) {
        if (!s->addr[i].used) { continue; }
        if (!best || (int32_t)(s->addr[i].seen - best->seen) > 0) { best = &s->addr[i]; }
    }
    return best ? best->ip : "";
}

/* Lexicographic, so a refresh that only changes which address was last
 * heard does not look like a new set. */
static void signature(const peer_t *s, char *dst, size_t cap) {
    const char *ips[ADDRS];
    int n = 0;
    for (int i = 0; i < ADDRS; i++) {
        if (s->addr[i].used) { ips[n++] = s->addr[i].ip; }
    }
    for (int i = 1; i < n; i++) {
        const char *v = ips[i];
        int j = i;
        while (j > 0 && strcmp(ips[j - 1], v) > 0) { ips[j] = ips[j - 1]; j--; }
        ips[j] = v;
    }
    size_t o = 0;
    for (int i = 0; i < n && o + 1 < cap; i++) {
        int w = snprintf(dst + o, cap - o, "%s%s", i ? "," : "", ips[i]);
        if (w < 0 || (size_t)w >= cap - o) { dst[0] = 0; return; }
        o += (size_t)w;
    }
    snprintf(dst + o, cap - o, "|%u|%s|%d", (unsigned)(s->port ? s->port : 80), s->board, s->assets);
}

static void ips_json(const peer_t *s, char *dst, size_t cap) {
    int idx[ADDRS];
    int n = 0;
    for (int i = 0; i < ADDRS; i++) { if (s->addr[i].used) { idx[n++] = i; } }
    for (int i = 1; i < n; i++) {
        int v = idx[i];
        int j = i;
        while (j > 0 && (int32_t)(s->addr[idx[j - 1]].seen - s->addr[v].seen) < 0) {
            idx[j] = idx[j - 1];
            j--;
        }
        idx[j] = v;
    }
    size_t o = 0;
    int w = snprintf(dst, cap, "[");
    if (w < 0 || (size_t)w >= cap) { dst[0] = 0; return; }
    o = (size_t)w;
    for (int i = 0; i < n && o + 1 < cap; i++) {
        w = snprintf(dst + o, cap - o, "%s\"%s\"", i ? "," : "", s->addr[idx[i]].ip);
        if (w < 0 || (size_t)w >= cap - o) { dst[0] = 0; return; }
        o += (size_t)w;
    }
    snprintf(dst + o, cap - o, "]");
}

static void emit_peer(peer_t *s, const char *event) {
    char ips[96];
    char body[384];
    ips_json(s, ips, sizeof ips);
    int n = snprintf(body, sizeof body,
                     "{\"name\":\"%s\",\"event\":\"%s\",\"ips\":%s,\"ip\":\"%s\",\"port\":%u,"
                     "\"board\":\"%s\",\"assets\":%d,\"age_ms\":%lu}",
                     s->name, event, ips[0] ? ips : "[]", primary_ip(s),
                     (unsigned)(s->port ? s->port : 80), s->board, s->assets,
                     (unsigned long)(now_ms() - s->seen));
    if (n > 0 && (size_t)n < sizeof body) { api_emit("mdns.peer", body); }
    if (strcmp(event, "down") == 0) {
        s->told = false;
        s->published[0] = 0;
    } else {
        s->told = true;
        signature(s, s->published, sizeof s->published);
    }
}

static void peers_flush(uint32_t now) {
    if (flushing) { return; }
    flushing = true;
    for (int i = 0; i < PEERS; i++) {
        peer_t *s = &peers[i];
        if (s->down_pending) {
            if (s->told) { emit_peer(s, "down"); }
            memset(s, 0, sizeof *s);
            continue;
        }
        if (!s->used) { continue; }
        bool dropped = false;
        for (int a = 0; a < ADDRS; a++) {
            if (!s->addr[a].used) { continue; }
            if ((uint32_t)(now - s->addr[a].seen) > DROP_MS) {
                s->addr[a].used = false;
                dropped = true;
            }
        }
        bool last_addr = dropped && addr_count(s) == 0;
        bool quiet = (uint32_t)(now - s->seen) > DROP_MS;
        if (last_addr || quiet) {
            if (s->told) { emit_peer(s, "down"); }
            memset(s, 0, sizeof *s);
            continue;
        }
        char sig[128];
        signature(s, sig, sizeof sig);
        if (!s->told) { emit_peer(s, "up"); }
        else if (strcmp(s->published, sig) != 0) { emit_peer(s, "update"); }
    }
    flushing = false;
}

static bool skip_us(peer_t *s) {
    if (!s) return true;
    bool self = addr_count(s) == 0 && our_name(s->name);
    for (int i = 0; i < ADDRS && !self; i++) {
        if (s->addr[i].used && ours(s->addr[i].ip)) { self = true; }
    }
    if (!self) { return false; }
    if (s->told) { s->down_pending = true; }
    s->used = false;
    return true;
}

static void label0(const u8_t *name, int len, char *dst, size_t cap) {
    dst[0] = 0;
    if (!name || len < 2) return;
    unsigned n = name[0];
    if (n == 0 || n >= cap || (int)n >= len) return;
    memcpy(dst, name + 1, n);
    dst[n] = 0;
}

static peer_t *slot_for(const char *name) {
    if (!name[0]) return NULL;
    peer_t *free_s = NULL, *old = NULL;
    for (int i = 0; i < PEERS; i++) {
        if (peers[i].down_pending) { continue; }
        if (peers[i].used && strcasecmp(peers[i].name, name) == 0) return &peers[i];
        if (!peers[i].used && !free_s) free_s = &peers[i];
        if (peers[i].used && (!old || (int32_t)(peers[i].seen - old->seen) < 0)) old = &peers[i];
    }
    peer_t *s = free_s ? free_s : old;
    if (!s) return NULL;
    if (s->used && strcasecmp(s->name, name) != 0) {
        /* The table is full. A name the client was told about still owes a
         * down, so park that and refuse this answer rather than renaming
         * the slot under them. A name never announced can be replaced. */
        if (s->told) {
            s->down_pending = true;
            s->used = false;
            return NULL;
        }
        s->used = false;
    }
    if (!s->used) {
        memset(s, 0, sizeof *s);
        snprintf(s->name, sizeof s->name, "%s", name);
        s->port = 80;
        s->assets = -1;
        s->used = true;
    }
    return s;
}

static void touch(peer_t *s) { if (s) s->seen = now_ms(); }

static void note_addr(peer_t *s, const char *ip) {
    if (!s || !ip || !ip[0]) { return; }
    addr_t *have = NULL, *free_a = NULL, *old = NULL;
    for (int i = 0; i < ADDRS; i++) {
        if (s->addr[i].used && strcmp(s->addr[i].ip, ip) == 0) { have = &s->addr[i]; }
        if (!s->addr[i].used && !free_a) { free_a = &s->addr[i]; }
        if (s->addr[i].used && (!old || (int32_t)(s->addr[i].seen - old->seen) < 0)) { old = &s->addr[i]; }
    }
    addr_t *a = have ? have : (free_a ? free_a : old);
    if (!a) { return; }
    if (!have) {
        snprintf(a->ip, sizeof a->ip, "%s", ip);
        a->used = true;
    }
    a->seen = now_ms();
}

static void on_answer(struct mdns_answer *ans, const char *varpart, int varlen, int flags, void *arg) {
    (void)flags;
    (void)arg;
    if (!browse_enabled || !ans || !varpart || varlen < 0) return;
    char owner[64];
    label0(ans->info.domain.name, ans->info.domain.length, owner, sizeof owner);
    if (ans->ttl == 0) {
        /* A goodbye. slot_for would otherwise recreate the name with an
         * empty address and keep it until DROP_MS. */
        if (ans->info.type == DNS_RRTYPE_PTR) {
            char inst[64];
            label0((const u8_t *)varpart, varlen, inst, sizeof inst);
            mdns_peers_drop_name(inst);
        } else {
            mdns_peers_drop_name(owner);
        }
        return;
    }
    if (ans->info.type == DNS_RRTYPE_PTR) {
        char inst[64];
        label0((const u8_t *)varpart, varlen, inst, sizeof inst);
        peer_t *p = slot_for(inst);
        touch(p);
        skip_us(p);
        return;
    }
    peer_t *s = slot_for(owner);
    if (!s) return;
    touch(s);
    if (ans->info.type == DNS_RRTYPE_A && varlen >= 4) {
        char ip[16];
        snprintf(ip, sizeof ip, "%u.%u.%u.%u",
                 (unsigned)(uint8_t)varpart[0], (unsigned)(uint8_t)varpart[1],
                 (unsigned)(uint8_t)varpart[2], (unsigned)(uint8_t)varpart[3]);
        note_addr(s, ip);
    } else if (ans->info.type == DNS_RRTYPE_SRV && varlen >= 6) {
        s->port = (uint16_t)(((uint8_t)varpart[4] << 8) | (uint8_t)varpart[5]);
    } else if (ans->info.type == DNS_RRTYPE_TXT) {
        int i = 0;
        while (i < varlen) {
            int n = (uint8_t)varpart[i++];
            if (n <= 0 || i + n > varlen) break;
            if (n > 6 && memcmp(varpart + i, "board=", 6) == 0) {
                int c = n - 6;
                if (c > (int)sizeof s->board - 1) c = (int)sizeof s->board - 1;
                memcpy(s->board, varpart + i + 6, (size_t)c);
                s->board[c] = 0;
            } else if (n > 7 && memcmp(varpart + i, "assets=", 7) == 0) {
                s->assets = varpart[i + 7] == '1' ? 1 : 0;
            }
            i += n;
        }
    }
    skip_us(s);
}

static void search_next(void) {
    struct netif *up[8];
    int n = 0;
    struct netif *nif;
    NETIF_FOREACH(nif) {
        if (n < 8 && !ip4_addr_isany(netif_ip4_addr(nif))) up[n++] = nif;
    }
    if (!n) return;
    if (req_on) {
        mdns_search_stop(req_id);
        req_on = false;
    }
    rot = (rot + 1) % n;
    if (mdns_search_service(NULL, "_btgw", DNSSD_PROTO_TCP, up[rot], on_answer, NULL, &req_id) == ERR_OK)
        req_on = true;
}

static bool parse_peers_json(const char *json, bool *out) {
    const char *p = strstr(json, "\"peers\"");
    if (!p) { return false; }
    p += 7;
    while (*p && *p != ':') { p++; }
    if (*p != ':') { return false; }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
    if (strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

void mdns_browse_init(void) {
    char buf[64];
    bool en = true;
    if (cfg_file_read(MDNS_PEERS_PATH, buf, sizeof buf) && parse_peers_json(buf, &en)) {
        browse_enabled = en;
        printf("mdns: peers %s from %s\n", browse_enabled ? "on" : "off", MDNS_PEERS_PATH);
    }
}

bool mdns_browse_enabled(void) { return browse_enabled; }

static void browse_step(uint32_t now) {
    peers_flush(now);
    if (!browse_enabled) { return; }
    if (next_ms && (int32_t)(now - next_ms) < 0) { return; }
    next_ms = now + 2000;
    search_next();
}

void mdns_browse_set_enabled(bool on) {
    if (browse_enabled == on) { return; }
    browse_enabled = on;
    browse_dirty = true;
    next_ms = 0;
    if (!on) {
        if (req_on) {
            mdns_search_stop(req_id);
            req_on = false;
        }
        for (int i = 0; i < PEERS; i++) {
            if (peers[i].told) {
                peers[i].down_pending = true;
                peers[i].used = false;
            } else {
                memset(&peers[i], 0, sizeof peers[i]);
            }
        }
        peers_flush(now_ms());
#if CONFIG_NET_HTTP_SERVER
        peer_fwd_close_all();
#endif
    } else {
        browse_step(now_ms());
    }
}

void mdns_browse_poll(void) {
    if (browse_dirty) {
        char body[32];
        snprintf(body, sizeof body, "{\"peers\":%s}", browse_enabled ? "true" : "false");
        if (cfg_file_write(MDNS_PEERS_PATH, body)) {
            browse_dirty = false;
            printf("mdns: peers %s stored\n", browse_enabled ? "on" : "off");
        }
    }
    browse_step(now_ms());
}

void mdns_browse_kick(void) {
    if (!browse_enabled) { return; }
    next_ms = 0;
    browse_step(now_ms());
}

bool mdns_peer_endpoint(const char *name, char *ip, size_t ip_cap, uint16_t *port) {
    if (!browse_enabled || !name || !name[0] || !ip || ip_cap < 8) return false;
    peers_flush(now_ms());
    for (int i = 0; i < PEERS; i++) {
        peer_t *s = &peers[i];
        if (!s->used || strcasecmp(s->name, name) != 0) continue;
        if (skip_us(s)) return false;
        const char *p = primary_ip(s);
        if (!p[0]) return false;
        snprintf(ip, ip_cap, "%s", p);
        if (port) *port = s->port ? s->port : 80;
        return true;
    }
    return false;
}

void mdns_peers_drop_name(const char *name) {
    if (!name || !name[0]) { return; }
    for (int i = 0; i < PEERS; i++) {
        if (peers[i].used && strcasecmp(peers[i].name, name) == 0) {
            if (peers[i].told) { peers[i].down_pending = true; }
            peers[i].used = false;
        }
    }
}

static void fill_view(const peer_t *s, mdns_peer_view_t *out) {
    int idx[ADDRS];
    int n = 0;
    for (int i = 0; i < ADDRS; i++) { if (s->addr[i].used) { idx[n++] = i; } }
    for (int i = 1; i < n; i++) {
        int v = idx[i];
        int j = i;
        while (j > 0 && (int32_t)(s->addr[idx[j - 1]].seen - s->addr[v].seen) < 0) {
            idx[j] = idx[j - 1];
            j--;
        }
        idx[j] = v;
    }
    memset(out, 0, sizeof *out);
    out->name = s->name;
    out->ip = primary_ip(s);
    out->n_ips = n;
    for (int i = 0; i < n && i < 4; i++) { out->ips[i] = s->addr[idx[i]].ip; }
    out->port = s->port ? s->port : 80;
    out->board = s->board;
    out->assets = s->assets;
    out->age_ms = now_ms() - s->seen;
    out->self = ours(out->ip);
}

bool mdns_peer_at(int index, mdns_peer_view_t *out) {
    if (!browse_enabled || !out || index < 0) { return false; }
    peers_flush(now_ms());
    int n = 0;
    for (int i = 0; i < PEERS; i++) {
        peer_t *s = &peers[i];
        if (!s->used) { continue; }
        if (skip_us(s)) { continue; }
        if (n++ != index) { continue; }
        fill_view(s, out);
        return true;
    }
    return false;
}

static peer_t *live_named(const char *name) {
    if (!name || !name[0]) { return NULL; }
    for (int i = 0; i < PEERS; i++) {
        if (peers[i].used && strcasecmp(peers[i].name, name) == 0 && !skip_us(&peers[i])) {
            return &peers[i];
        }
    }
    return NULL;
}

static size_t write_peer(char *dst, size_t cap, const peer_t *s, const char *event) {
    char ips[96];
    ips_json(s, ips, sizeof ips);
    const char *ip = primary_ip(s);
    unsigned port = s->port ? s->port : 80;
    unsigned long age = (unsigned long)(now_ms() - s->seen);
    if (event) {
        return (size_t)snprintf(dst, cap,
                                "{\"name\":\"%s\",\"event\":\"%s\",\"ips\":%s,\"ip\":\"%s\",\"port\":%u,"
                                "\"board\":\"%s\",\"assets\":%d,\"age_ms\":%lu}",
                                s->name, event, ips[0] ? ips : "[]", ip, port, s->board, s->assets, age);
    }
    return (size_t)snprintf(dst, cap,
                            "{\"name\":\"%s\",\"ip\":\"%s\",\"ips\":%s,\"port\":%u,\"board\":\"%s\","
                            "\"assets\":%d,\"age_ms\":%lu,\"self\":%s}",
                            s->name, ip, ips[0] ? ips : "[]", port, s->board, s->assets, age,
                            ours(ip) ? "true" : "false");
}

size_t mdns_peer_one_json(const char *name, char *dst, size_t cap) {
    if (!dst || cap < 8) { return 0; }
    if (!browse_enabled) { dst[0] = 0; return 0; }
    peers_flush(now_ms());
    peer_t *s = live_named(name);
    if (!s) { dst[0] = 0; return 0; }
    size_t n = write_peer(dst, cap, s, "up");
    if (n >= cap) { dst[0] = 0; return 0; }
    return n;
}

size_t mdns_peers_json(char *dst, size_t cap) {
    if (!browse_enabled) {
        return (size_t)snprintf(dst, cap, "{\"enabled\":false,\"peers\":[]}");
    }
    peers_flush(now_ms());
    size_t n = (size_t)snprintf(dst, cap, "{\"enabled\":true,\"peers\":[");
    bool first = true;
    for (int i = 0; i < PEERS; i++) {
        peer_t *s = &peers[i];
        if (!s->used || skip_us(s)) { continue; }
        char one[320];
        size_t w = write_peer(one, sizeof one, s, NULL);
        if (w == 0 || w >= sizeof one) { continue; }
        if (n + w + 2 >= cap) { break; }
        n += (size_t)snprintf(dst + n, cap - n, "%s%s", first ? "" : ",", one);
        first = false;
    }
    n += (size_t)snprintf(dst + n, cap - n, "]}");
    return n;
}

#endif
