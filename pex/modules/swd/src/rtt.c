#include "pex.h"
#include "rtt.h"
#include "rtt_log.h"

#ifdef CONFIG_SWD_RTT

#define RTT_SCAN_CHUNK        512u
#define RTT_SCAN_CHUNKS_TICK  8u
#define RTT_SCAN_BUDGET_MS    8u
#define RTT_POLL_CHUNK        256u
#define RTT_HDR_BYTES         24u
#define RTT_DESC_BYTES        24u
#define RTT_META_CHANS        8u
#define RTT_NAME_MAX          16u

typedef struct {
    uint32_t pBuffer;
    uint32_t SizeOfBuffer;
    uint32_t WrOff;
    uint32_t RdOff;
} rtt_chan_t;

typedef struct {
    char     name[RTT_NAME_MAX];
    uint32_t size;
} rtt_meta_t;

typedef struct {
    uint8_t  used;
    char     mod_name[24];
    uint32_t fn_addr;
    void    *arg;
    uint32_t ch_mask;
} rtt_sub_t;

static struct {
    adiv5_ctx_t *dap;
    int          active;
    int          attached;
    int          ws_emit;
    int          task_id;
    uint32_t     cb_addr;
    uint32_t     scan_start;
    uint32_t     scan_end;
    uint32_t     scan_cur;
    uint32_t     ch_mask;
    uint32_t     poll_ms;
    uint32_t     n_up;
    uint32_t     n_down;
    uint32_t     rx_bytes;
    uint32_t     tx_bytes;
    rtt_meta_t   up_meta[RTT_META_CHANS];
    rtt_meta_t   down_meta[RTT_META_CHANS];
    uint8_t      overlap[15];
    int          have_overlap;
    rtt_sub_t    subs[SWD_RTT_MAX_SUBS];
    /* Pull ring for channel 0 (for non-callback PEX consumers) */
    uint8_t      pull_buf[SWD_RTT_PULL_CAP];
    uint32_t     pull_wr;
    uint32_t     pull_rd;
} s_rtt;

static const uint8_t RTT_MAGIC[16] = {
    'S', 'E', 'G', 'G', 'E', 'R', ' ', 'R', 'T', 'T', 0, 0, 0, 0, 0, 0
};

static uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void pull_push(const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        uint32_t nxt = (s_rtt.pull_wr + 1u) % SWD_RTT_PULL_CAP;
        if (nxt == s_rtt.pull_rd) {
            s_rtt.pull_rd = (s_rtt.pull_rd + 1u) % SWD_RTT_PULL_CAP;
        }
        s_rtt.pull_buf[s_rtt.pull_wr] = data[i];
        s_rtt.pull_wr = nxt;
    }
}

static void read_meta_chan(uint32_t idx, int is_down, rtt_meta_t *out) {
    memset(out, 0, sizeof *out);
    uint32_t off = RTT_HDR_BYTES + (is_down ? (s_rtt.n_up + idx) : idx) * RTT_DESC_BYTES;
    uint32_t words[3];
    if (adiv5_mem_read_words(s_rtt.dap, s_rtt.cb_addr + off, words, 3) != PEX_OK) { return; }
    uint32_t name_ptr = words[0];
    out->size = words[2];
    if (name_ptr != 0u && name_ptr != 0xFFFFFFFFu) {
        uint8_t raw[RTT_NAME_MAX];
        if (adiv5_mem_read(s_rtt.dap, name_ptr, raw, sizeof raw) == PEX_OK) {
            size_t o = 0;
            for (size_t i = 0; i + 1u < sizeof raw; i++) {
                if (raw[i] == 0u) { break; }
                if (raw[i] >= 0x20u && raw[i] < 0x7Fu) { out->name[o++] = (char)raw[i]; }
            }
            out->name[o] = '\0';
        }
    }
}

static void write_meta_array(pex_jw_t *w, const char *key, const rtt_meta_t *meta, uint32_t count) {
    if (count > RTT_META_CHANS) { count = RTT_META_CHANS; }
    pex_jw_arr(w, key);
    for (uint32_t i = 0; i < count; i++) {
        pex_jw_obj(w, NULL);
        pex_jw_int(w, "id", (int64_t)i);
        pex_jw_str(w, "name", meta[i].name);
        pex_jw_int(w, "size", (int64_t)meta[i].size);
        pex_jw_end(w);
    }
    pex_jw_end(w);
}

static int parse_cb(uint32_t cb_addr) {
    uint8_t hdr[RTT_HDR_BYTES];
    int rc = adiv5_mem_read(s_rtt.dap, cb_addr, hdr, RTT_HDR_BYTES);
    if (rc < 0) { return rc; }
    if (memcmp(hdr, RTT_MAGIC, 16) != 0) { return PEX_ENOENT; }
    uint32_t nup = rd_u32_le(hdr + 16);
    uint32_t ndn = rd_u32_le(hdr + 20);
    if (nup == 0 || nup > 16u || ndn > 16u) { return PEX_EFORMAT; }
    s_rtt.cb_addr = cb_addr;
    s_rtt.n_up = nup;
    s_rtt.n_down = ndn;
    s_rtt.attached = 1;

    uint32_t ulim = nup > RTT_META_CHANS ? RTT_META_CHANS : nup;
    uint32_t dlim = ndn > RTT_META_CHANS ? RTT_META_CHANS : ndn;
    for (uint32_t i = 0; i < ulim; i++) { read_meta_chan(i, 0, &s_rtt.up_meta[i]); }
    for (uint32_t i = 0; i < dlim; i++) { read_meta_chan(i, 1, &s_rtt.down_meta[i]); }

    char ev[384];
    pex_jw_t w;
    pex_jw_init(&w, ev, sizeof ev);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "addr", (int64_t)cb_addr);
    pex_jw_int(&w, "up", (int64_t)nup);
    pex_jw_int(&w, "down", (int64_t)ndn);
    write_meta_array(&w, "up_ch", s_rtt.up_meta, ulim);
    write_meta_array(&w, "down_ch", s_rtt.down_meta, dlim);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("swd.rtt.attached", ev); }
    return PEX_OK;
}

static int read_chan_desc(uint32_t idx, int is_down, rtt_chan_t *out) {
    uint32_t off = RTT_HDR_BYTES + (is_down ? (s_rtt.n_up + idx) : idx) * RTT_DESC_BYTES;
    uint32_t words[4];
    int rc = adiv5_mem_read_words(s_rtt.dap, s_rtt.cb_addr + off + 4u, words, 4);
    if (rc < 0) { return rc; }
    out->pBuffer = words[0];
    out->SizeOfBuffer = words[1];
    out->WrOff = words[2];
    out->RdOff = words[3];
    return PEX_OK;
}

static void dispatch_up_chunk(uint32_t ch, const uint8_t *data, uint32_t len) {
    s_rtt.rx_bytes += len;
    if (ch == 0) { pull_push(data, len); }
    swd_rtt_log_feed(ch, data, len);

    if (s_rtt.ws_emit) {
        static char ev[RTT_POLL_CHUNK * 2u + 64u];
        pex_jw_t w;
        pex_jw_init(&w, ev, sizeof ev);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "ch", (int64_t)ch);
        pex_jw_hex(&w, "hex", data, len);
        pex_jw_end(&w);
        if (pex_jw_finish(&w) > 0) { pex_bus_emit("swd.rtt.up", ev); }
    }

    uint32_t bit = (ch < 32u) ? (1u << ch) : 0u;
    for (int i = 0; i < SWD_RTT_MAX_SUBS; i++) {
        rtt_sub_t *s = &s_rtt.subs[i];
        if (!s->used || !(s->ch_mask & bit)) { continue; }
        pex_mod_t *m = pex_find(s->mod_name);
        if (!m) {
            s->used = 0;
            continue;
        }
        uint64_t rc = pex_call(m, s->fn_addr, ch, (uint32_t)(uintptr_t)data,
                               len, (uint32_t)(uintptr_t)s->arg);
        if ((int32_t)rc == PEX_EFAULT) {
            s->used = 0;
        }
    }
}

static int rtt_poll_task(void *arg) {
    (void)arg;
    if (!s_rtt.active || !s_rtt.dap || !s_rtt.dap->connected) {
        s_rtt.task_id = 0;
        s_rtt.active = 0;
        return PEX_TASK_DONE;
    }

    if (!s_rtt.attached) {
        uint32_t t0 = pex_ms();
        for (uint32_t step = 0; step < RTT_SCAN_CHUNKS_TICK; step++) {
            if (s_rtt.scan_cur >= s_rtt.scan_end) {
                s_rtt.scan_cur = s_rtt.scan_start;
                s_rtt.have_overlap = 0;
                break;
            }
            uint32_t rem = s_rtt.scan_end - s_rtt.scan_cur;
            uint32_t n = rem > RTT_SCAN_CHUNK ? RTT_SCAN_CHUNK : rem;
            static uint8_t buf[15u + RTT_SCAN_CHUNK];
            uint32_t pre = s_rtt.have_overlap ? 15u : 0u;
            if (pre) { memcpy(buf, s_rtt.overlap, 15u); }
            if (adiv5_mem_read(s_rtt.dap, s_rtt.scan_cur, buf + pre, n) != PEX_OK) {
                break;
            }
            uint32_t total = pre + n;
            for (uint32_t i = 0; i + 16u <= total; i++) {
                if (memcmp(buf + i, RTT_MAGIC, 16u) == 0) {
                    uint32_t found = s_rtt.scan_cur - pre + i;
                    if (parse_cb(found) == PEX_OK) { return PEX_TASK_AGAIN; }
                }
            }
            if (total >= 15u) {
                memcpy(s_rtt.overlap, buf + total - 15u, 15u);
                s_rtt.have_overlap = 1;
            }
            s_rtt.scan_cur += n;
            if ((uint32_t)(pex_ms() - t0) >= RTT_SCAN_BUDGET_MS) { break; }
        }
        return PEX_TASK_AGAIN;
    }

    uint32_t max_ch = s_rtt.n_up > 8u ? 8u : s_rtt.n_up;
    for (uint32_t ch = 0; ch < max_ch; ch++) {
        if (!(s_rtt.ch_mask & (1u << ch))) { continue; }
        rtt_chan_t c;
        if (read_chan_desc(ch, 0, &c) != PEX_OK) { continue; }
        if (c.pBuffer == 0 || c.SizeOfBuffer < 2u || c.WrOff >= c.SizeOfBuffer || c.RdOff >= c.SizeOfBuffer) {
            continue;
        }
        if (c.WrOff == c.RdOff) { continue; }

        uint32_t avail = (c.WrOff > c.RdOff) ? (c.WrOff - c.RdOff) : (c.SizeOfBuffer - c.RdOff + c.WrOff);
        uint32_t want = avail > RTT_POLL_CHUNK ? RTT_POLL_CHUNK : avail;
        static uint8_t data[RTT_POLL_CHUNK];
        uint32_t first = c.SizeOfBuffer - c.RdOff;
        if (first > want) { first = want; }
        if (adiv5_mem_read(s_rtt.dap, c.pBuffer + c.RdOff, data, first) != PEX_OK) { continue; }
        if (want > first) {
            if (adiv5_mem_read(s_rtt.dap, c.pBuffer, data + first, want - first) != PEX_OK) { continue; }
        }
        uint32_t new_rd = (c.RdOff + want) % c.SizeOfBuffer;
        uint32_t desc_off = RTT_HDR_BYTES + ch * RTT_DESC_BYTES + 16u;
        if (adiv5_mem_write32(s_rtt.dap, s_rtt.cb_addr + desc_off, new_rd) != PEX_OK) { continue; }

        dispatch_up_chunk(ch, data, want);
    }
    swd_rtt_log_pump();
    return PEX_TASK_AGAIN;
}

void swd_rtt_init(adiv5_ctx_t *dap) {
    memset(&s_rtt, 0, sizeof s_rtt);
    s_rtt.dap = dap;
    swd_rtt_log_init();
}

void swd_rtt_deinit(void) {
    swd_rtt_stop();
    swd_rtt_log_deinit();
    memset(s_rtt.subs, 0, sizeof s_rtt.subs);
}

int swd_rtt_start(uint32_t cb_addr, int has_addr, uint32_t ch_mask, uint32_t poll_ms, int ws_emit,
                  uint32_t scan_start, uint32_t scan_len) {
    if (!s_rtt.dap || !s_rtt.dap->connected) { return PEX_ESTATE; }
    swd_rtt_stop();
    s_rtt.ch_mask = ch_mask ? ch_mask : 1u;
    s_rtt.poll_ms = poll_ms ? poll_ms : CONFIG_SWD_RTT_POLL_MS;
    s_rtt.ws_emit = ws_emit;
    s_rtt.scan_start = scan_start ? scan_start : CONFIG_SWD_RTT_SCAN_START;
    uint32_t slen = scan_len ? scan_len : CONFIG_SWD_RTT_SCAN_LEN;
    s_rtt.scan_end = s_rtt.scan_start + slen;
    s_rtt.scan_cur = s_rtt.scan_start;
    s_rtt.have_overlap = 0;
    s_rtt.attached = 0;
    s_rtt.rx_bytes = 0;
    s_rtt.tx_bytes = 0;
    memset(s_rtt.up_meta, 0, sizeof s_rtt.up_meta);
    memset(s_rtt.down_meta, 0, sizeof s_rtt.down_meta);
    s_rtt.pull_wr = s_rtt.pull_rd = 0;

    if (has_addr) {
        int rc = parse_cb(cb_addr);
        if (rc == PEX_ENOENT) {
            /* Target may be halted at boot before SEGGER_RTT_Init(); poll this exact address. */
            s_rtt.scan_start = cb_addr;
            s_rtt.scan_end   = cb_addr + RTT_HDR_BYTES;
            s_rtt.scan_cur   = cb_addr;
        } else if (rc < 0) {
            return rc;
        }
    }

    int tid = pex_sched_every(s_rtt.poll_ms, rtt_poll_task, NULL);
    if (tid <= 0) { return tid < 0 ? tid : PEX_ENOMEM; }
    s_rtt.task_id = tid;
    s_rtt.active = 1;
    return PEX_OK;
}

void swd_rtt_stop(void) {
    if (s_rtt.task_id > 0) {
        pex_sched_cancel(s_rtt.task_id);
        s_rtt.task_id = 0;
    }
    s_rtt.active = 0;
    s_rtt.attached = 0;
}

uint32_t swd_rtt_last_cb_addr(void) {
    return s_rtt.cb_addr;
}

int swd_rtt_write_ch(uint32_t ch, const uint8_t *data, uint32_t len) {
    if (!s_rtt.attached || !s_rtt.dap || !s_rtt.dap->connected) { return PEX_ESTATE; }
    if (ch >= s_rtt.n_down || !data) { return PEX_EINVAL; }
    if (len == 0) { return 0; }

    rtt_chan_t c;
    int rc = read_chan_desc(ch, 1, &c);
    if (rc < 0) { return rc; }
    if (c.pBuffer == 0 || c.SizeOfBuffer < 2u || c.WrOff >= c.SizeOfBuffer || c.RdOff >= c.SizeOfBuffer) {
        return PEX_EFORMAT;
    }

    uint32_t free_sp = (c.RdOff > c.WrOff) ? (c.RdOff - c.WrOff - 1u)
                                           : (c.SizeOfBuffer - c.WrOff + c.RdOff - 1u);
    if (free_sp == 0) { return PEX_EAGAIN; }
    uint32_t put = len > free_sp ? free_sp : len;
    uint32_t first = c.SizeOfBuffer - c.WrOff;
    if (first > put) { first = put; }

    rc = adiv5_mem_write(s_rtt.dap, c.pBuffer + c.WrOff, data, first);
    if (rc < 0) { return rc; }
    if (put > first) {
        rc = adiv5_mem_write(s_rtt.dap, c.pBuffer, data + first, put - first);
        if (rc < 0) { return rc; }
    }
    uint32_t new_wr = (c.WrOff + put) % c.SizeOfBuffer;
    uint32_t desc_off = RTT_HDR_BYTES + (s_rtt.n_up + ch) * RTT_DESC_BYTES + 12u;
    rc = adiv5_mem_write32(s_rtt.dap, s_rtt.cb_addr + desc_off, new_wr);
    if (rc < 0) { return rc; }
    s_rtt.tx_bytes += put;
    return (int)put;
}

int swd_rtt_read_pull(uint32_t ch, uint8_t *out, uint32_t cap) {
    if (ch != 0 || !out) { return PEX_EINVAL; }
    uint32_t n = 0;
    while (n < cap && s_rtt.pull_rd != s_rtt.pull_wr) {
        out[n++] = s_rtt.pull_buf[s_rtt.pull_rd];
        s_rtt.pull_rd = (s_rtt.pull_rd + 1u) % SWD_RTT_PULL_CAP;
    }
    return (int)n;
}

int swd_rtt_sub_add(const char *mod_name, uint32_t fn_addr, void *arg, uint32_t ch_mask) {
    if (!mod_name || !mod_name[0] || !fn_addr) { return PEX_EINVAL; }
    if (!pex_find(mod_name)) { return PEX_ENOENT; }
    for (int i = 0; i < SWD_RTT_MAX_SUBS; i++) {
        if (!s_rtt.subs[i].used) {
            s_rtt.subs[i].used = 1;
            pex_snprintf(s_rtt.subs[i].mod_name, sizeof s_rtt.subs[i].mod_name, "%s", mod_name);
            s_rtt.subs[i].fn_addr = fn_addr;
            s_rtt.subs[i].arg = arg;
            s_rtt.subs[i].ch_mask = ch_mask ? ch_mask : 1u;
            return i;
        }
    }
    return PEX_ENOMEM;
}

int swd_rtt_sub_del(int id) {
    if (id < 0 || id >= SWD_RTT_MAX_SUBS || !s_rtt.subs[id].used) { return PEX_ENOENT; }
    s_rtt.subs[id].used = 0;
    return PEX_OK;
}

int swd_rtt_status_json(char *dst, size_t cap) {
    int subs = 0;
    for (int i = 0; i < SWD_RTT_MAX_SUBS; i++) {
        if (s_rtt.subs[i].used) { subs++; }
    }
    pex_jw_t w;
    pex_jw_init(&w, dst, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "active", s_rtt.active);
    pex_jw_bool(&w, "attached", s_rtt.attached);
    pex_jw_int(&w, "cb_addr", (int64_t)s_rtt.cb_addr);
    pex_jw_int(&w, "up", (int64_t)s_rtt.n_up);
    pex_jw_int(&w, "down", (int64_t)s_rtt.n_down);
    pex_jw_int(&w, "ch_mask", (int64_t)s_rtt.ch_mask);
    pex_jw_int(&w, "poll_ms", (int64_t)s_rtt.poll_ms);
    pex_jw_bool(&w, "ws_emit", s_rtt.ws_emit);
    pex_jw_int(&w, "subs", subs);
    pex_jw_int(&w, "scan_start", (int64_t)s_rtt.scan_start);
    pex_jw_int(&w, "scan_end", (int64_t)s_rtt.scan_end);
    pex_jw_int(&w, "scan_cur", (int64_t)s_rtt.scan_cur);
    pex_jw_int(&w, "rx_bytes", (int64_t)s_rtt.rx_bytes);
    pex_jw_int(&w, "tx_bytes", (int64_t)s_rtt.tx_bytes);
    if (s_rtt.attached) {
        write_meta_array(&w, "up_ch", s_rtt.up_meta, s_rtt.n_up);
        write_meta_array(&w, "down_ch", s_rtt.down_meta, s_rtt.n_down);
    }
    pex_jw_obj(&w, "log");
    swd_rtt_log_write_fields(&w);
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

#endif
