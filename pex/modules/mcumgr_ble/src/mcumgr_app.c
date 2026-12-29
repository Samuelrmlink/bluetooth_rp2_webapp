/*
 * BLE MCUmgr SMP OTA Central PEX Module (mcumgr_ble)
 *
 * Connects to any Zephyr / Mynewt BLE peripheral exposing the standard MCUmgr
 * SMP service (8d53dc1d-1db7-4cd3-868b-8a527460aa84) and characteristic
 * (da2e7828-fbce-4e01-ae9e-261174997c48), and exposes WebSocket bus ops:
 *
 *   mcumgr.scan   : {action: "start"|"stop"|"list", duration_ms, name_prefix, smp_only}
 *   mcumgr.ctl    : {action: "status"|"connect"|"disconnect", addr, name}
 *   mcumgr.cmd    : {op: "echo"|"params"|"list"|"test"|"confirm"|"reset", data, hash}
 *   mcumgr.upload : {action: "start"|"begin"|"chunk"|"abort"|"status", ...}
 *
 * Events emitted on the bus:
 *   mcumgr.ready      : BLE link ready & SMP notify subscribed
 *   mcumgr.down       : BLE link dropped or connect failed
 *   mcumgr.rsp        : response to mcumgr.cmd
 *   mcumgr.progress   : periodic file upload progress
 *   mcumgr.chunk.done : completion of a streamed mcumgr.upload chunk
 *   mcumgr.done       : completion of autonomous file upload
 */
#include "pex.h"
#include "sha256.h"
#include "smp_cbor.h"
#include <string.h>

PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);
PEX_WEAK_IMPORT(pex_bus_declare_events);

static const char SMP_SVC_UUID[] = "8d53dc1d-1db7-4cd3-868b-8a527460aa84";
static const char SMP_CHR_UUID[] = "da2e7828-fbce-4e01-ae9e-261174997c48";

enum {
    UP_IDLE = 0,
    UP_FILE_OPEN,
    UP_FILE_HASH,
    UP_FILE_SEEK,
    UP_FILE_READ,
    UP_FILE_SEND,
    UP_FILE_LIST,
    UP_FILE_STATE,
    UP_FILE_RESET,
    UP_STREAM_IDLE,
    UP_STREAM_SEND,
};

enum {
    CMD_NONE = 0,
    CMD_ECHO,
    CMD_PARAMS,
    CMD_LIST,
    CMD_TEST,
    CMD_CONFIRM,
    CMD_RESET,
    CMD_UPLOAD_PKT,
};

static struct {
    int        running;
    int        bt_listen_id;
    int        tick_id;
    int        quiet_id;
    uint32_t   quiet_ms;

    /* BLE connection state */
    int        have_peer;
    uint8_t    peer[6];
    char       want_name[32];
    int        auto_connect;
    int        connecting;
    int        ready;
    uint32_t   conn_t0;
    int        smp_chr;
    int        mtu;
    int        max_gatt;

    /* SMP TX / RX framing + retransmit */
    uint8_t    seq;
    uint8_t    tx_buf[300];
    uint32_t   tx_len;
    uint32_t   tx_sent;
    int        tx_busy;

    int        req_active;
    int        req_kind;
    uint8_t    req_seq;
    uint32_t   req_sent_ms;
    int        req_retries;

    uint8_t    rx_buf[1024];
    uint32_t   rx_len;

    /* Upload state (autonomous FS or WebSocket streaming) */
    int        up_state;
    int        up_fd;
    uint32_t   up_image;
    uint32_t   up_total;
    uint32_t   up_off;
    uint32_t   up_last_prog;
    uint32_t   up_t0;
    uint8_t    up_sha[32];
    int        up_have_sha;
    int        up_test;
    int        up_confirm;
    int        up_reset;
    uint8_t    up_slot_hash[32];
    int        up_have_slot_hash;
    mcu_sha256_t sha_ctx;
    uint8_t    io_buf[1024];
    uint32_t   io_base;
    uint32_t   io_have;
} s_mc;

/* ---- helpers -------------------------------------------------------------- */
static int reply_err(char *reply, size_t cap, int rc, const char *msg) {
    pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    return rc;
}

static int hex_decode(const char *hex, uint8_t *out, size_t max_bytes) {
    size_t n = strlen(hex);
    if ((n & 1u) != 0u || n / 2u > max_bytes) { return PEX_EINVAL; }
    for (size_t i = 0; i < n / 2u; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[i * 2u + (size_t)j];
            uint8_t d;
            if (c >= '0' && c <= '9') { d = (uint8_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint8_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint8_t)(c - 'A' + 10); }
            else { return PEX_EINVAL; }
            b = (uint8_t)((b << 4) | d);
        }
        out[i] = b;
    }
    return (int)(n / 2u);
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') { return c - 'A'; }
    if (c >= 'a' && c <= 'z') { return c - 'a' + 26; }
    if (c >= '0' && c <= '9') { return c - '0' + 52; }
    if (c == '+') { return 62; }
    if (c == '/') { return 63; }
    return -1;
}

static int b64_decode(const char *s, uint8_t *out, size_t cap) {
    uint32_t acc = 0;
    size_t out_n = 0;
    int bits = 0;
    for (; *s; s++) {
        char c = *s;
        if (c == '=' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (c == '=') { break; }
            continue;
        }
        int v = b64_val(c);
        if (v < 0) { return PEX_EINVAL; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out_n >= cap) { return PEX_ENOSPC; }
            out[out_n++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return (int)out_n;
}

static void release_quiet(void) {
    if (s_mc.quiet_id > 0) {
        pex_bt_quiet_release(s_mc.quiet_id);
        s_mc.quiet_id = 0;
    }
}

static void acquire_quiet(void) {
    uint32_t now = pex_ms();
    if (s_mc.quiet_id > 0) {
        if ((uint32_t)(now - s_mc.quiet_ms) >= 60000u) {
            int left = pex_bt_quiet_extend(s_mc.quiet_id, 180000u);
            if (left < 0) { s_mc.quiet_id = 0; }
            else { s_mc.quiet_ms = now; }
        }
        return;
    }
    int id = pex_bt_quiet(180000u);
    if (id > 0) {
        s_mc.quiet_id = id;
        s_mc.quiet_ms = now;
    }
}

static void close_up_fd(void) {
    if (s_mc.up_fd >= 0) {
        pex_fs_close(s_mc.up_fd);
        s_mc.up_fd = -1;
    }
}

static void emit_down(const char *reason) {
    char buf[128];
    char addr_s[18] = "";
    if (s_mc.have_peer) { pex_bt_addr_str(s_mc.peer, addr_s); }
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "addr", addr_s);
    pex_jw_str(&w, "reason", reason ? reason : "disconnected");
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.down", buf); }
}

static void emit_up_done(int rc, const char *err) {
    char buf[224];
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "rc", rc);
    pex_jw_int(&w, "bytes", (int64_t)s_mc.up_off);
    pex_jw_int(&w, "total", (int64_t)s_mc.up_total);
    pex_jw_int(&w, "elapsed_ms", (int64_t)(pex_ms() - s_mc.up_t0));
    if (s_mc.up_have_slot_hash) {
        pex_jw_hex(&w, "hash", s_mc.up_slot_hash, 32u);
    } else if (s_mc.up_have_sha) {
        pex_jw_hex(&w, "hash", s_mc.up_sha, 32u);
    }
    if (err && err[0]) { pex_jw_str(&w, "error", err); }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.done", buf); }
}

static void emit_chunk_done(int rc, const char *err) {
    char buf[192];
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "rc", rc);
    pex_jw_int(&w, "off", (int64_t)s_mc.up_off);
    pex_jw_int(&w, "total", (int64_t)s_mc.up_total);
    pex_jw_bool(&w, "done", rc == PEX_OK && s_mc.up_off >= s_mc.up_total);
    if (err && err[0]) { pex_jw_str(&w, "error", err); }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.chunk.done", buf); }
}

static void emit_progress(void) {
    char buf[128];
    uint32_t pct = s_mc.up_total ? (uint32_t)(((uint64_t)s_mc.up_off * 100u) / s_mc.up_total) : 100u;
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "off", (int64_t)s_mc.up_off);
    pex_jw_int(&w, "total", (int64_t)s_mc.up_total);
    pex_jw_int(&w, "pct", (int64_t)pct);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.progress", buf); }
}

static void abort_upload_state(int rc, const char *why) {
    int st = s_mc.up_state;
    close_up_fd();
    s_mc.up_state = UP_IDLE;
    s_mc.req_active = 0;
    s_mc.req_kind = CMD_NONE;
    if (st >= UP_FILE_OPEN && st <= UP_FILE_RESET) {
        emit_up_done(rc, why);
    } else if (st == UP_STREAM_SEND) {
        emit_chunk_done(rc, why);
    }
}

/* ---- Low-level SMP over BLE GATT TX --------------------------------------- */
static int tx_pump(void) {
    if (!s_mc.ready || s_mc.smp_chr < 0 || s_mc.tx_sent >= s_mc.tx_len) {
        s_mc.tx_busy = 0;
        return PEX_OK;
    }
    uint32_t rem = s_mc.tx_len - s_mc.tx_sent;
    uint32_t chunk = (uint32_t)(s_mc.max_gatt > 0 ? s_mc.max_gatt : 20);
    if (rem > chunk) { rem = chunk; }
    int want_done = (s_mc.tx_sent + rem < s_mc.tx_len) ? 1 : 0;
    int rc = pex_bt_write(s_mc.peer, s_mc.smp_chr, s_mc.tx_buf + s_mc.tx_sent, rem, 0, want_done);
    if (rc == PEX_EBUSY || rc == PEX_EAGAIN) {
        /* Controller TX credits busy; retry on next tick */
        s_mc.tx_busy = 2;
        return PEX_OK;
    }
    if (rc < 0) {
        s_mc.tx_busy = 0;
        return rc;
    }
    s_mc.tx_sent += rem;
    s_mc.tx_busy = want_done ? 1 : 0;
    return PEX_OK;
}

static int smp_send_frame(int kind, uint8_t op, uint16_t group, uint8_t id,
                          const uint8_t *cbor, size_t cbor_len) {
    if (!s_mc.ready || s_mc.smp_chr < 0) { return PEX_ESTATE; }
    if (SMP_HDR_LEN + cbor_len > sizeof s_mc.tx_buf) { return PEX_ENOSPC; }

    uint8_t sq = ++s_mc.seq;
    smp_hdr_t h = { op, 0u, (uint16_t)cbor_len, group, sq, id };
    smp_hdr_encode(s_mc.tx_buf, &h);
    if (cbor_len > 0u) { memcpy(s_mc.tx_buf + SMP_HDR_LEN, cbor, cbor_len); }
    s_mc.tx_len = (uint32_t)(SMP_HDR_LEN + cbor_len);
    s_mc.tx_sent = 0;
    s_mc.tx_busy = 0;

    s_mc.req_active = 1;
    s_mc.req_kind = kind;
    s_mc.req_seq = sq;
    s_mc.req_sent_ms = pex_ms();
    s_mc.req_retries = 0;
    s_mc.rx_len = 0;
    return tx_pump();
}

static int smp_send_empty(int kind, uint8_t op, uint16_t group, uint8_t id) {
    uint8_t body[4];
    smp_cw_t w;
    smp_cw_init(&w, body, sizeof body);
    smp_cw_map(&w, 0u);
    return smp_send_frame(kind, op, group, id, body, w.len);
}

static int smp_send_state_write(int kind, const uint8_t hash[32], int confirm) {
    uint8_t body[80];
    smp_cw_t w;
    smp_cw_init(&w, body, sizeof body);
    smp_cw_map(&w, hash ? 2u : 1u);
    smp_cw_tstr(&w, "confirm");
    smp_cw_bool(&w, confirm);
    if (hash) {
        smp_cw_tstr(&w, "hash");
        smp_cw_bstr(&w, hash, 32u);
    }
    if (w.err) { return PEX_ENOSPC; }
    return smp_send_frame(kind, SMP_OP_WRITE, SMP_GRP_IMG, SMP_IMG_STATE, body, w.len);
}

/* Build & send one ImageUploadWrite packet starting at s_mc.up_off using bytes in s_mc.io_buf. */
static int send_upload_pkt(void) {
    if (s_mc.up_off < s_mc.io_base || s_mc.up_off >= s_mc.io_base + s_mc.io_have) {
        return PEX_EINVAL;
    }
    uint32_t avail = (s_mc.io_base + s_mc.io_have) - s_mc.up_off;
    uint32_t rem_total = s_mc.up_total - s_mc.up_off;
    if (avail > rem_total) { avail = rem_total; }

    int first = (s_mc.up_off == 0u);
    /* Size payload to fit inside a single BLE GATT write when MTU allows (>= 100B). */
    uint32_t max_pkt = (uint32_t)(s_mc.max_gatt >= 100 ? s_mc.max_gatt : 160);
    if (max_pkt > sizeof s_mc.tx_buf) { max_pkt = sizeof s_mc.tx_buf; }
    uint32_t overhead = first ? 78u : 28u;
    uint32_t take = (max_pkt > overhead + 16u) ? (max_pkt - overhead) : 16u;
    if (take > avail) { take = avail; }
    /* Keep intermediate writes 4-byte aligned when not finishing the image */
    if (s_mc.up_off + take < s_mc.up_total && take > 4u) {
        take &= ~3u;
    }

    uint8_t body[292];
    smp_cw_t w;
    smp_cw_init(&w, body, sizeof body);
    uint32_t pairs = first ? (s_mc.up_have_sha ? 5u : 4u) : 2u;
    smp_cw_map(&w, pairs);
    smp_cw_tstr(&w, "data");
    smp_cw_bstr(&w, s_mc.io_buf + (s_mc.up_off - s_mc.io_base), take);
    if (first) {
        smp_cw_tstr(&w, "image");
        smp_cw_uint(&w, s_mc.up_image);
        smp_cw_tstr(&w, "len");
        smp_cw_uint(&w, s_mc.up_total);
    }
    smp_cw_tstr(&w, "off");
    smp_cw_uint(&w, s_mc.up_off);
    if (first && s_mc.up_have_sha) {
        smp_cw_tstr(&w, "sha");
        smp_cw_bstr(&w, s_mc.up_sha, 32u);
    }
    if (w.err) { return PEX_ENOSPC; }
    return smp_send_frame(CMD_UPLOAD_PKT, SMP_OP_WRITE, SMP_GRP_IMG, SMP_IMG_UPLOAD, body, w.len);
}

/* ---- Cooperative FS callbacks for autonomous file OTA --------------------- */
static void on_fs_read(void *arg, int rc);
static void on_fs_seek(void *arg, int rc);

static void file_next_read(void) {
    if (s_mc.up_off >= s_mc.up_total) {
        close_up_fd();
        emit_progress();
        if (s_mc.up_test || s_mc.up_confirm) {
            s_mc.up_state = UP_FILE_LIST;
            int rc = smp_send_empty(CMD_LIST, SMP_OP_READ, SMP_GRP_IMG, SMP_IMG_STATE);
            if (rc < 0) { abort_upload_state(rc, "image list failed"); }
        } else if (s_mc.up_reset) {
            s_mc.up_state = UP_FILE_RESET;
            int rc = smp_send_empty(CMD_RESET, SMP_OP_WRITE, SMP_GRP_OS, SMP_OS_RESET);
            if (rc < 0) { abort_upload_state(rc, "os reset failed"); }
        } else {
            s_mc.up_state = UP_IDLE;
            emit_up_done(PEX_OK, NULL);
        }
        return;
    }
    /* If current offset is already buffered in io_buf, send right away */
    if (s_mc.io_have > 0u && s_mc.up_off >= s_mc.io_base &&
        s_mc.up_off < s_mc.io_base + s_mc.io_have) {
        s_mc.up_state = UP_FILE_SEND;
        int rc = send_upload_pkt();
        if (rc < 0) { abort_upload_state(rc, "BLE write failed"); }
        return;
    }
    s_mc.up_state = UP_FILE_SEEK;
    int rc = pex_fs_seek(s_mc.up_fd, s_mc.up_off, on_fs_seek, NULL);
    if (rc != PEX_EPENDING) { on_fs_seek(NULL, rc); }
}

static void on_fs_seek(void *arg, int rc) {
    (void)arg;
    if (s_mc.up_state != UP_FILE_SEEK) { return; }
    if (rc < 0) { abort_upload_state(rc, "fs seek failed"); return; }
    uint32_t want = s_mc.up_total - s_mc.up_off;
    if (want > sizeof s_mc.io_buf) { want = sizeof s_mc.io_buf; }
    s_mc.up_state = UP_FILE_READ;
    int rrc = pex_fs_read(s_mc.up_fd, s_mc.io_buf, want, on_fs_read, NULL);
    if (rrc != PEX_EPENDING) { on_fs_read(NULL, rrc); }
}

static void on_fs_read(void *arg, int rc) {
    (void)arg;
    if (s_mc.up_state == UP_FILE_HASH) {
        if (rc < 0) { abort_upload_state(rc, "fs hash read failed"); return; }
        if (rc > 0) {
            mcu_sha256_update(&s_mc.sha_ctx, s_mc.io_buf, (size_t)rc);
            s_mc.io_base += (uint32_t)rc;
        }
        if (rc == 0 || s_mc.io_base >= s_mc.up_total) {
            mcu_sha256_final(&s_mc.sha_ctx, s_mc.up_sha);
            s_mc.up_have_sha = 1;
            s_mc.io_base = 0;
            s_mc.io_have = 0;
            s_mc.up_off = 0;
            file_next_read();
            return;
        }
        uint32_t want = s_mc.up_total - s_mc.io_base;
        if (want > sizeof s_mc.io_buf) { want = sizeof s_mc.io_buf; }
        int rrc = pex_fs_read(s_mc.up_fd, s_mc.io_buf, want, on_fs_read, NULL);
        if (rrc != PEX_EPENDING) { on_fs_read(NULL, rrc); }
        return;
    }
    if (s_mc.up_state == UP_FILE_READ) {
        if (rc <= 0) { abort_upload_state(rc < 0 ? rc : PEX_EIO, "fs read failed"); return; }
        s_mc.io_base = s_mc.up_off;
        s_mc.io_have = (uint32_t)rc;
        s_mc.up_state = UP_FILE_SEND;
        int wrc = send_upload_pkt();
        if (wrc < 0) { abort_upload_state(wrc, "BLE write failed"); }
    }
}

static void on_fs_open(void *arg, int rc) {
    (void)arg;
    if (s_mc.up_state != UP_FILE_OPEN) {
        if (rc >= 0) { pex_fs_close(rc); }
        return;
    }
    if (rc < 0) { abort_upload_state(rc, "fs open failed"); return; }
    int32_t sz = pex_fs_size(rc);
    if (sz <= 0) {
        pex_fs_close(rc);
        abort_upload_state(PEX_EFORMAT, "empty image file");
        return;
    }
    s_mc.up_fd = rc;
    s_mc.up_total = (uint32_t)sz;
    s_mc.up_off = 0;
    s_mc.up_last_prog = 0;
    s_mc.io_base = 0;
    s_mc.io_have = 0;

    if (!s_mc.up_have_sha) {
        mcu_sha256_init(&s_mc.sha_ctx);
        s_mc.up_state = UP_FILE_HASH;
        uint32_t want = s_mc.up_total > sizeof s_mc.io_buf ? (uint32_t)sizeof s_mc.io_buf : s_mc.up_total;
        int rrc = pex_fs_read(s_mc.up_fd, s_mc.io_buf, want, on_fs_read, NULL);
        if (rrc != PEX_EPENDING) { on_fs_read(NULL, rrc); }
        return;
    }
    file_next_read();
}

/* ---- SMP Response Handling ------------------------------------------------ */
static void emit_cmd_rsp(const char *op_name, const smp_rsp_t *rsp, int parse_rc) {
    static char buf[1024];
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "op", op_name);
    if (parse_rc < 0) {
        pex_jw_int(&w, "rc", PEX_EFORMAT);
        pex_jw_end(&w);
        if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.rsp", buf); }
        return;
    }
    int eff_rc = rsp->has_err ? rsp->err_rc : (rsp->has_rc ? rsp->rc : 0);
    pex_jw_int(&w, "rc", eff_rc);
    if (rsp->has_err) { pex_jw_int(&w, "err_group", (int64_t)rsp->err_group); }
    if (rsp->has_echo) { pex_jw_str(&w, "r", rsp->echo); }
    if (rsp->has_params) {
        pex_jw_int(&w, "buf_size", (int64_t)rsp->buf_size);
        pex_jw_int(&w, "buf_count", (int64_t)rsp->buf_count);
    }
    if (rsp->has_off) { pex_jw_int(&w, "off", (int64_t)rsp->off); }
    if (rsp->n_slots > 0) {
        pex_jw_arr(&w, "images");
        for (int i = 0; i < rsp->n_slots; i++) {
            const smp_slot_t *sl = &rsp->slots[i];
            pex_jw_obj(&w, NULL);
            pex_jw_int(&w, "image", (int64_t)sl->image);
            pex_jw_int(&w, "slot", (int64_t)sl->slot);
            pex_jw_str(&w, "version", sl->version);
            if (sl->has_hash) { pex_jw_hex(&w, "hash", sl->hash, 32u); }
            pex_jw_bool(&w, "bootable", sl->bootable);
            pex_jw_bool(&w, "pending", sl->pending);
            pex_jw_bool(&w, "confirmed", sl->confirmed);
            pex_jw_bool(&w, "active", sl->active);
            pex_jw_bool(&w, "permanent", sl->permanent);
            pex_jw_end(&w);
        }
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.rsp", buf); }
}

static const char *cmd_name(int k) {
    if (k == CMD_ECHO)    { return "echo"; }
    if (k == CMD_PARAMS)  { return "params"; }
    if (k == CMD_LIST)    { return "list"; }
    if (k == CMD_TEST)    { return "test"; }
    if (k == CMD_CONFIRM) { return "confirm"; }
    if (k == CMD_RESET)   { return "reset"; }
    return "upload";
}

static void on_smp_packet(const smp_hdr_t *hdr, const uint8_t *payload, size_t len) {
    if (!s_mc.req_active || hdr->seq != s_mc.req_seq) { return; }

    int kind = s_mc.req_kind;
    s_mc.req_active = 0;
    s_mc.req_kind = CMD_NONE;

    smp_rsp_t rsp;
    int prc = smp_cbor_parse_rsp(payload, len, &rsp);
    int smp_rc = (prc < 0) ? -1 : (rsp.has_err ? rsp.err_rc : (rsp.has_rc ? rsp.rc : 0));

    /* Autonomous file upload state machine */
    if (s_mc.up_state == UP_FILE_SEND && kind == CMD_UPLOAD_PKT) {
        if (prc < 0 || smp_rc != 0 || !rsp.has_off) {
            abort_upload_state(PEX_EIO, "target refused upload chunk");
            return;
        }
        s_mc.up_off = rsp.off;
        if (s_mc.up_off - s_mc.up_last_prog >= 4096u || s_mc.up_off >= s_mc.up_total) {
            s_mc.up_last_prog = s_mc.up_off;
            emit_progress();
        }
        file_next_read();
        return;
    }
    if (s_mc.up_state == UP_FILE_LIST && kind == CMD_LIST) {
        if (prc < 0 || smp_rc != 0) {
            abort_upload_state(PEX_EIO, "post-upload image list failed");
            return;
        }
        /* Pick the newly uploaded inactive slot (prefer slot==1, else !active) */
        const smp_slot_t *pick = NULL;
        for (int i = 0; i < rsp.n_slots; i++) {
            if (rsp.slots[i].image == s_mc.up_image && rsp.slots[i].slot == 1u && rsp.slots[i].has_hash) {
                pick = &rsp.slots[i];
                break;
            }
        }
        if (!pick) {
            for (int i = 0; i < rsp.n_slots; i++) {
                if (!rsp.slots[i].active && rsp.slots[i].has_hash) { pick = &rsp.slots[i]; break; }
            }
        }
        if (!pick) {
            abort_upload_state(PEX_ENOENT, "uploaded image slot not found");
            return;
        }
        memcpy(s_mc.up_slot_hash, pick->hash, 32u);
        s_mc.up_have_slot_hash = 1;
        s_mc.up_state = UP_FILE_STATE;
        int rc = smp_send_state_write(s_mc.up_confirm ? CMD_CONFIRM : CMD_TEST,
                                      s_mc.up_slot_hash, s_mc.up_confirm);
        if (rc < 0) { abort_upload_state(rc, "image state write failed"); }
        return;
    }
    if (s_mc.up_state == UP_FILE_STATE && (kind == CMD_TEST || kind == CMD_CONFIRM)) {
        if (prc < 0 || smp_rc != 0) {
            abort_upload_state(PEX_EIO, "image test/confirm refused");
            return;
        }
        if (s_mc.up_reset) {
            s_mc.up_state = UP_FILE_RESET;
            int rc = smp_send_empty(CMD_RESET, SMP_OP_WRITE, SMP_GRP_OS, SMP_OS_RESET);
            if (rc < 0) { abort_upload_state(rc, "os reset failed"); }
            return;
        }
        s_mc.up_state = UP_IDLE;
        emit_up_done(PEX_OK, NULL);
        return;
    }
    if (s_mc.up_state == UP_FILE_RESET && kind == CMD_RESET) {
        s_mc.up_state = UP_IDLE;
        emit_up_done(smp_rc == 0 ? PEX_OK : PEX_EIO, smp_rc == 0 ? NULL : "os reset refused");
        return;
    }

    /* Streaming chunk upload state machine */
    if (s_mc.up_state == UP_STREAM_SEND && kind == CMD_UPLOAD_PKT) {
        if (prc < 0 || smp_rc != 0 || !rsp.has_off) {
            s_mc.up_state = UP_STREAM_IDLE;
            emit_chunk_done(PEX_EIO, "target refused upload chunk");
            return;
        }
        s_mc.up_off = rsp.off;
        if (s_mc.up_off < s_mc.io_base + s_mc.io_have && s_mc.up_off < s_mc.up_total) {
            int rc = send_upload_pkt();
            if (rc < 0) {
                s_mc.up_state = UP_STREAM_IDLE;
                emit_chunk_done(rc, "BLE write failed");
            }
            return;
        }
        s_mc.up_state = (s_mc.up_off >= s_mc.up_total) ? UP_IDLE : UP_STREAM_IDLE;
        emit_chunk_done(PEX_OK, NULL);
        return;
    }

    /* Standalone interactive mcumgr.cmd response */
    emit_cmd_rsp(cmd_name(kind), &rsp, prc);
}

static void complete_gatt_ready(void) {
    s_mc.connecting = 0;
    int chr = pex_bt_find(s_mc.peer, SMP_SVC_UUID, SMP_CHR_UUID, 0);
    if (chr < 0) {
        pex_bt_disconnect(s_mc.peer);
        s_mc.ready = 0;
        release_quiet();
        emit_down("SMP characteristic not found");
        return;
    }
    int sub = pex_bt_subscribe(s_mc.peer, chr, 1);
    if (sub < 0) {
        pex_bt_disconnect(s_mc.peer);
        s_mc.ready = 0;
        release_quiet();
        emit_down("SMP subscribe failed");
        return;
    }
    int mtu = pex_bt_mtu(s_mc.peer);
    if (mtu < 23) { mtu = 23; }
    int mg = mtu - 3;
    if (mg > 252) { mg = 252; }
    if (mg < 20) { mg = 20; }
    s_mc.smp_chr = chr;
    s_mc.mtu = mtu;
    s_mc.max_gatt = mg;
    s_mc.ready = 1;
    s_mc.rx_len = 0;

    char buf[160], addr_s[18];
    pex_bt_addr_str(s_mc.peer, addr_s);
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof buf);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "addr", addr_s);
    pex_jw_int(&w, "mtu", mtu);
    pex_jw_int(&w, "max_gatt", mg);
    pex_jw_int(&w, "chr", chr);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("mcumgr.ready", buf); }
}

/* ---- BLE Event & Periodic Timer Callbacks --------------------------------- */
static void on_bt_event(void *arg, const pex_bt_event_t *ev) {
    (void)arg;
    if (!ev || !s_mc.have_peer) { return; }
    if (memcmp(ev->addr, s_mc.peer, 6u) != 0) { return; }

    if (ev->kind == PEX_BT_LINK_UP) {
        return;
    }
    if (ev->kind == PEX_BT_READY) {
        complete_gatt_ready();
        return;
    }
    if (ev->kind == PEX_BT_LINK_DOWN || ev->kind == PEX_BT_FAILED) {
        int was_up = s_mc.ready || s_mc.connecting;
        s_mc.connecting = 0;
        s_mc.ready = 0;
        s_mc.smp_chr = -1;
        s_mc.tx_busy = 0;
        release_quiet();
        if (s_mc.up_state == UP_FILE_RESET) {
            /* Target rebooting immediately on OS_RESET often drops BLE before RSP arrives! */
            s_mc.req_active = 0;
            s_mc.up_state = UP_IDLE;
            emit_up_done(PEX_OK, NULL);
        } else if (s_mc.up_state != UP_IDLE) {
            abort_upload_state(PEX_EIO, "BLE link dropped");
        } else if (s_mc.req_active) {
            int k = s_mc.req_kind;
            s_mc.req_active = 0;
            s_mc.req_kind = CMD_NONE;
            smp_rsp_t empty;
            memset(&empty, 0, sizeof empty);
            if (k == CMD_RESET) {
                emit_cmd_rsp("reset", &empty, 0);
            } else {
                empty.has_rc = 1; empty.rc = PEX_EIO;
                emit_cmd_rsp(cmd_name(k), &empty, 0);
            }
        }
        if (was_up) {
            emit_down(ev->kind == PEX_BT_FAILED ? "connect failed" : "link down");
        }
        return;
    }
    if (ev->kind == PEX_BT_WRITE) {
        if (s_mc.tx_busy && ev->status == 0) {
            tx_pump();
        }
        return;
    }
    if (ev->kind == PEX_BT_NOTIFY && ev->chr == s_mc.smp_chr && ev->data && ev->len > 0u) {
        if (s_mc.rx_len + ev->len > sizeof s_mc.rx_buf) {
            s_mc.rx_len = 0;
            return;
        }
        memcpy(s_mc.rx_buf + s_mc.rx_len, ev->data, ev->len);
        s_mc.rx_len += ev->len;
        if (s_mc.rx_len >= SMP_HDR_LEN) {
            smp_hdr_t h;
            if (smp_hdr_decode(s_mc.rx_buf, s_mc.rx_len, &h) == 0) {
                uint32_t expect = (uint32_t)SMP_HDR_LEN + h.len;
                if (expect > sizeof s_mc.rx_buf) {
                    s_mc.rx_len = 0;
                    return;
                }
                if (s_mc.rx_len >= expect) {
                    s_mc.rx_len = 0;
                    on_smp_packet(&h, s_mc.rx_buf + SMP_HDR_LEN, h.len);
                }
            }
        }
    }
}

static int on_tick(void *arg) {
    (void)arg;
    if (!s_mc.running) { s_mc.tick_id = 0; return PEX_TASK_DONE; }

    uint32_t now = pex_ms();

    if (s_mc.ready) {
        acquire_quiet();
        if (s_mc.tx_busy == 2) {
            s_mc.tx_busy = 0;
            tx_pump();
        }
    }

    /* Name-based scan-and-connect polling */
    if (s_mc.auto_connect && !s_mc.connecting && !s_mc.ready) {
        pex_bt_dev_t devs[8];
        int n = pex_bt_devices(devs, 8u, s_mc.want_name[0] ? s_mc.want_name : NULL,
                               s_mc.want_name[0] ? NULL : SMP_SVC_UUID);
        if (n > 0) {
            s_mc.auto_connect = 0;
            pex_bt_scan_stop();
            memcpy(s_mc.peer, devs[0].addr, 6u);
            s_mc.have_peer = 1;
            acquire_quiet();
            s_mc.connecting = 1;
            s_mc.conn_t0 = now;
            int rc = pex_bt_connect(s_mc.peer);
            if (rc == PEX_OK || rc == PEX_EPENDING) {
                int gatt_rdy = 0;
                if (rc == PEX_OK && !s_mc.ready &&
                    pex_bt_state(s_mc.peer, &gatt_rdy) == PEX_BT_CONNECTED && gatt_rdy) {
                    complete_gatt_ready();
                }
            } else {
                s_mc.connecting = 0;
                release_quiet();
                emit_down("connect start failed");
            }
        } else if ((uint32_t)(now - s_mc.conn_t0) >= 15000u) {
            s_mc.auto_connect = 0;
            pex_bt_scan_stop();
            emit_down("scan timeout");
        }
    }

    if (s_mc.connecting && (uint32_t)(now - s_mc.conn_t0) >= 15000u) {
        s_mc.connecting = 0;
        pex_bt_disconnect(s_mc.peer);
        release_quiet();
        emit_down("connect timeout");
    }

    /* SMP request retry / timeout */
    if (s_mc.req_active && (uint32_t)(now - s_mc.req_sent_ms) >= 1500u) {
        if (s_mc.req_retries < 6 && s_mc.ready) {
            s_mc.req_retries++;
            s_mc.req_sent_ms = now;
            s_mc.tx_sent = 0;
            s_mc.tx_busy = 0;
            s_mc.rx_len = 0;
            tx_pump();
        } else {
            int k = s_mc.req_kind;
            s_mc.req_active = 0;
            s_mc.req_kind = CMD_NONE;
            if (s_mc.up_state != UP_IDLE && s_mc.up_state != UP_STREAM_IDLE) {
                abort_upload_state(PEX_EAGAIN, "SMP timeout");
            } else {
                smp_rsp_t rsp;
                memset(&rsp, 0, sizeof rsp);
                rsp.has_rc = 1;
                rsp.rc = PEX_EAGAIN;
                emit_cmd_rsp(cmd_name(k), &rsp, 0);
            }
        }
    }

    return PEX_TASK_AGAIN;
}

/* ---- WebSocket Bus Handlers ----------------------------------------------- */
static int op_scan(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[16] = "list";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "start") == 0) {
        int64_t dur = 5000;
        pex_json_int(params, "duration_ms", &dur);
        if (dur < 0) { dur = 5000; }
        int rc = pex_bt_scan((uint32_t)dur, 1);
        if (rc < 0) { return reply_err(reply, cap, rc, "scan start failed"); }
        pex_snprintf(reply, cap, "{\"scanning\":true,\"duration_ms\":%d}", (int)dur);
        return (int)strlen(reply);
    }
    if (strcmp(act, "stop") == 0) {
        pex_bt_scan_stop();
        pex_snprintf(reply, cap, "{\"scanning\":false}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "list") == 0) {
        char pfx[32] = "";
        int smp_only = 1;
        pex_json_str(params, "name_prefix", pfx, sizeof pfx);
        pex_json_bool(params, "smp_only", &smp_only);
        pex_bt_dev_t devs[12];
        int n = pex_bt_devices(devs, 12u, pfx[0] ? pfx : NULL, smp_only ? SMP_SVC_UUID : NULL);
        if (n < 0) { return reply_err(reply, cap, n, "scan list failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "scanning", pex_bt_scanning());
        pex_jw_arr(&w, "devices");
        for (int i = 0; i < n; i++) {
            char addr_s[18];
            pex_bt_addr_str(devs[i].addr, addr_s);
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "addr", addr_s);
            pex_jw_str(&w, "name", devs[i].name);
            pex_jw_int(&w, "rssi", devs[i].rssi);
            pex_jw_end(&w);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown scan action");
}

static int op_ctl(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "status") == 0) {
        char addr_s[18] = "";
        if (s_mc.have_peer) { pex_bt_addr_str(s_mc.peer, addr_s); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ready", s_mc.ready);
        pex_jw_bool(&w, "connecting", s_mc.connecting || s_mc.auto_connect);
        if (s_mc.have_peer) { pex_jw_str(&w, "addr", addr_s); }
        pex_jw_int(&w, "mtu", s_mc.mtu);
        pex_jw_int(&w, "max_gatt", s_mc.max_gatt);
        pex_jw_int(&w, "chr", s_mc.smp_chr);
        pex_jw_int(&w, "upload_state", s_mc.up_state);
        pex_jw_int(&w, "off", (int64_t)s_mc.up_off);
        pex_jw_int(&w, "total", (int64_t)s_mc.up_total);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }
    if (strcmp(act, "disconnect") == 0) {
        s_mc.auto_connect = 0;
        if (s_mc.up_state != UP_IDLE) { abort_upload_state(PEX_EINVAL, "aborted by disconnect"); }
        if (s_mc.have_peer) { pex_bt_disconnect(s_mc.peer); }
        s_mc.connecting = 0;
        s_mc.ready = 0;
        s_mc.smp_chr = -1;
        release_quiet();
        pex_snprintf(reply, cap, "{\"disconnected\":true}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "connect") == 0) {
        if (s_mc.ready || s_mc.connecting) {
            return reply_err(reply, cap, PEX_EBUSY, "already connected or connecting");
        }
        char addr_s[24] = "";
        char name_s[32] = "";
        if (pex_json_str(params, "addr", addr_s, sizeof addr_s) && addr_s[0]) {
            uint8_t a[6];
            if (pex_bt_addr(addr_s, a) != PEX_OK) {
                return reply_err(reply, cap, PEX_EINVAL, "invalid BLE addr");
            }
            memcpy(s_mc.peer, a, 6u);
            s_mc.have_peer = 1;
            s_mc.auto_connect = 0;
            acquire_quiet();
            s_mc.connecting = 1;
            s_mc.conn_t0 = pex_ms();
            int rc = pex_bt_connect(s_mc.peer);
            if (rc < 0 && rc != PEX_EPENDING) {
                s_mc.connecting = 0;
                release_quiet();
                return reply_err(reply, cap, rc, "pex_bt_connect failed");
            }
            int gatt_rdy = 0;
            if (rc == PEX_OK && !s_mc.ready &&
                pex_bt_state(s_mc.peer, &gatt_rdy) == PEX_BT_CONNECTED && gatt_rdy) {
                complete_gatt_ready();
            }
            pex_snprintf(reply, cap, "{\"connecting\":true,\"addr\":\"%s\"}", addr_s);
            return (int)strlen(reply);
        }
        pex_json_str(params, "name", name_s, sizeof name_s);
        pex_snprintf(s_mc.want_name, sizeof s_mc.want_name, "%s", name_s);
        s_mc.auto_connect = 1;
        s_mc.conn_t0 = pex_ms();
        int src = pex_bt_scan(15000u, 1);
        if (src < 0) {
            s_mc.auto_connect = 0;
            return reply_err(reply, cap, src, "scan start failed");
        }
        pex_snprintf(reply, cap, "{\"scanning\":true,\"name\":\"%s\"}", s_mc.want_name);
        return (int)strlen(reply);
    }
    return reply_err(reply, cap, PEX_EINVAL, "unknown ctl action");
}

static int op_cmd(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    if (!s_mc.ready) { return reply_err(reply, cap, PEX_ESTATE, "not connected"); }
    if (s_mc.req_active || (s_mc.up_state != UP_IDLE && s_mc.up_state != UP_STREAM_IDLE)) {
        return reply_err(reply, cap, PEX_EBUSY, "SMP request busy");
    }
    char op[16] = "";
    if (!pex_json_str(params, "op", op, sizeof op)) {
        return reply_err(reply, cap, PEX_EINVAL, "need op");
    }

    int rc = PEX_EINVAL;
    if (strcmp(op, "echo") == 0) {
        char data[80] = "ping";
        pex_json_str(params, "data", data, sizeof data);
        uint8_t body[96];
        smp_cw_t w;
        smp_cw_init(&w, body, sizeof body);
        smp_cw_map(&w, 1u);
        smp_cw_tstr(&w, "d");
        smp_cw_tstr(&w, data);
        rc = w.err ? PEX_ENOSPC : smp_send_frame(CMD_ECHO, SMP_OP_WRITE, SMP_GRP_OS, SMP_OS_ECHO, body, w.len);
    } else if (strcmp(op, "params") == 0) {
        rc = smp_send_empty(CMD_PARAMS, SMP_OP_READ, SMP_GRP_OS, SMP_OS_PARAMS);
    } else if (strcmp(op, "list") == 0) {
        rc = smp_send_empty(CMD_LIST, SMP_OP_READ, SMP_GRP_IMG, SMP_IMG_STATE);
    } else if (strcmp(op, "test") == 0 || strcmp(op, "confirm") == 0) {
        int is_conf = (strcmp(op, "confirm") == 0);
        char hhex[72] = "";
        uint8_t hbin[32];
        const uint8_t *hp = NULL;
        if (pex_json_str(params, "hash", hhex, sizeof hhex) && hhex[0]) {
            if (hex_decode(hhex, hbin, 32u) != 32) {
                return reply_err(reply, cap, PEX_EINVAL, "hash must be 64 hex chars");
            }
            hp = hbin;
        } else if (!is_conf) {
            return reply_err(reply, cap, PEX_EINVAL, "test requires 64-hex hash");
        }
        rc = smp_send_state_write(is_conf ? CMD_CONFIRM : CMD_TEST, hp, is_conf);
    } else if (strcmp(op, "reset") == 0) {
        rc = smp_send_empty(CMD_RESET, SMP_OP_WRITE, SMP_GRP_OS, SMP_OS_RESET);
    } else {
        return reply_err(reply, cap, PEX_EINVAL, "unknown mcumgr op");
    }

    if (rc < 0) { return reply_err(reply, cap, rc, "SMP send failed"); }
    pex_snprintf(reply, cap, "{\"accepted\":true,\"op\":\"%s\",\"seq\":%u}", op, (unsigned)s_mc.req_seq);
    return (int)strlen(reply);
}

static int op_upload(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "status") == 0) {
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "state", s_mc.up_state);
        pex_jw_int(&w, "off", (int64_t)s_mc.up_off);
        pex_jw_int(&w, "total", (int64_t)s_mc.up_total);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }
    if (strcmp(act, "abort") == 0) {
        abort_upload_state(PEX_EINVAL, "aborted");
        pex_snprintf(reply, cap, "{\"aborted\":true}");
        return (int)strlen(reply);
    }
    if (!s_mc.ready) { return reply_err(reply, cap, PEX_ESTATE, "not connected"); }

    if (strcmp(act, "start") == 0) {
        if (s_mc.up_state != UP_IDLE || s_mc.req_active) {
            return reply_err(reply, cap, PEX_EBUSY, "upload or cmd already active");
        }
        char path[96];
        if (!pex_json_str(params, "path", path, sizeof path) || !path[0]) {
            return reply_err(reply, cap, PEX_EINVAL, "need path (sd:/... or lfs:/...)");
        }
        int64_t img = 0;
        int test = 1, confirm = 0, reset = 0;
        pex_json_int(params, "image", &img);
        pex_json_bool(params, "test", &test);
        pex_json_bool(params, "confirm", &confirm);
        pex_json_bool(params, "reset", &reset);

        s_mc.up_image = (uint32_t)(img >= 0 ? img : 0);
        s_mc.up_test = (test != 0);
        s_mc.up_confirm = (confirm != 0);
        s_mc.up_reset = (reset != 0);
        s_mc.up_have_sha = 0;
        s_mc.up_have_slot_hash = 0;
        s_mc.up_t0 = pex_ms();

        char shex[72] = "";
        if (pex_json_str(params, "sha256", shex, sizeof shex) && shex[0]) {
            if (hex_decode(shex, s_mc.up_sha, 32u) != 32) {
                return reply_err(reply, cap, PEX_EINVAL, "sha256 must be 64 hex chars");
            }
            s_mc.up_have_sha = 1;
        }

        s_mc.up_state = UP_FILE_OPEN;
        int rc = pex_fs_open(path, PEX_FS_READ, on_fs_open, NULL);
        if (rc != PEX_EPENDING) { on_fs_open(NULL, rc); }
        if (s_mc.up_state == UP_IDLE) {
            return reply_err(reply, cap, PEX_EIO, "failed to open image file");
        }
        pex_snprintf(reply, cap, "{\"started\":true,\"path\":\"%s\"}", path);
        return (int)strlen(reply);
    }

    if (strcmp(act, "begin") == 0) {
        if (s_mc.up_state != UP_IDLE || s_mc.req_active) {
            return reply_err(reply, cap, PEX_EBUSY, "upload or cmd already active");
        }
        int64_t sz = 0, img = 0;
        if (!pex_json_int(params, "size", &sz) || sz <= 0) {
            return reply_err(reply, cap, PEX_EINVAL, "need positive size");
        }
        pex_json_int(params, "image", &img);
        s_mc.up_total = (uint32_t)sz;
        s_mc.up_image = (uint32_t)(img >= 0 ? img : 0);
        s_mc.up_off = 0;
        s_mc.up_t0 = pex_ms();
        s_mc.up_have_sha = 0;
        s_mc.up_have_slot_hash = 0;
        char shex[72] = "";
        if (pex_json_str(params, "sha256", shex, sizeof shex) && shex[0]) {
            if (hex_decode(shex, s_mc.up_sha, 32u) != 32) {
                return reply_err(reply, cap, PEX_EINVAL, "sha256 must be 64 hex chars");
            }
            s_mc.up_have_sha = 1;
        }
        s_mc.up_state = UP_STREAM_IDLE;
        pex_snprintf(reply, cap, "{\"ready\":true,\"size\":%u,\"max_chunk\":%u,\"max_gatt\":%d}",
                     (unsigned)s_mc.up_total, (unsigned)sizeof s_mc.io_buf, s_mc.max_gatt);
        return (int)strlen(reply);
    }

    if (strcmp(act, "chunk") == 0) {
        if (s_mc.up_state != UP_STREAM_IDLE || s_mc.req_active) {
            return reply_err(reply, cap, PEX_EBUSY, "stream not ready or busy");
        }
        int64_t off = -1;
        if (!pex_json_int(params, "off", &off) || off < 0) {
            return reply_err(reply, cap, PEX_EINVAL, "need off");
        }
        static char b64[1420];
        if (!pex_json_str(params, "b64", b64, sizeof b64)) {
            return reply_err(reply, cap, PEX_EINVAL, "need b64");
        }
        int n = b64_decode(b64, s_mc.io_buf, sizeof s_mc.io_buf);
        if (n <= 0) { return reply_err(reply, cap, n < 0 ? n : PEX_EINVAL, "bad b64"); }

        s_mc.io_base = (uint32_t)off;
        s_mc.io_have = (uint32_t)n;
        s_mc.up_off = (uint32_t)off;
        s_mc.up_state = UP_STREAM_SEND;
        int rc = send_upload_pkt();
        if (rc < 0) {
            s_mc.up_state = UP_STREAM_IDLE;
            return reply_err(reply, cap, rc, "BLE write failed");
        }
        pex_snprintf(reply, cap, "{\"accepted\":true,\"off\":%u,\"len\":%d}", (unsigned)off, n);
        return (int)strlen(reply);
    }

    return reply_err(reply, cap, PEX_EINVAL, "unknown upload action");
}

/* ---- Module Entry Point --------------------------------------------------- */
static void stop_all(void) {
    s_mc.running = 0;
    s_mc.auto_connect = 0;
    close_up_fd();
    if (s_mc.tick_id > 0) { pex_sched_cancel(s_mc.tick_id); s_mc.tick_id = 0; }
    if (s_mc.bt_listen_id > 0) { pex_bt_unlisten(s_mc.bt_listen_id); s_mc.bt_listen_id = 0; }
    if (s_mc.have_peer && (s_mc.ready || s_mc.connecting)) { pex_bt_disconnect(s_mc.peer); }
    release_quiet();
    pex_bus_op_remove("mcumgr.scan");
    pex_bus_op_remove("mcumgr.ctl");
    pex_bus_op_remove("mcumgr.cmd");
    pex_bus_op_remove("mcumgr.upload");
    if (pex_has(17u) >= 0x00010000u && pex_avail(pex_ui_unregister)) {
        (void)pex_ui_unregister("mcumgr_ble");
    }
    s_mc.ready = 0;
    s_mc.connecting = 0;
    s_mc.up_state = UP_IDLE;
    s_mc.req_active = 0;
}

int pex_main(const pex_host_t *host, uint32_t event, void *arg) {
    (void)host;
    (void)arg;
    if (event == PEX_INIT) {
        memset(&s_mc, 0, sizeof s_mc);
        s_mc.up_fd = -1;
        s_mc.smp_chr = -1;
        return PEX_OK;
    }
    if (event == PEX_APP_RUN) {
        if (s_mc.running) { return PEX_OK; }
        s_mc.running = 1;
        s_mc.bt_listen_id = pex_bt_listen(NULL, on_bt_event, NULL);
        if (s_mc.bt_listen_id < 0) { stop_all(); return s_mc.bt_listen_id; }
        s_mc.tick_id = pex_sched_every(100u, on_tick, NULL);
        if (s_mc.tick_id < 0) { stop_all(); return s_mc.tick_id; }
        int rc;
        if ((rc = pex_bus_op("mcumgr.scan", op_scan, NULL)) < 0 ||
            (rc = pex_bus_op("mcumgr.ctl", op_ctl, NULL)) < 0 ||
            (rc = pex_bus_op("mcumgr.cmd", op_cmd, NULL)) < 0 ||
            (rc = pex_bus_op("mcumgr.upload", op_upload, NULL)) < 0) {
            stop_all();
            return rc;
        }
        if (pex_avail(pex_bus_declare_events)) {
            static const pex_ev_desc_t k_evs[] = {
                { "mcumgr.ready",      PEX_EV_STATE, 0u },
                { "mcumgr.down",       PEX_EV_STATE, 0u },
                { "mcumgr.rsp",        PEX_EV_RPC,   0u },
                { "mcumgr.progress",   PEX_EV_HIGH,  0u },
                { "mcumgr.chunk.done", PEX_EV_RPC,   0u },
                { "mcumgr.done",       PEX_EV_RPC,   0u },
            };
            (void)pex_bus_declare_events(k_evs, 6u);
        }
        if (pex_has(17u) >= 0x00010000u && pex_avail(pex_ui_register)) {
            (void)pex_ui_register("mcumgr_ble", "MCUmgr BLE Flasher", "js/pexui/mcumgr_ble/index.js");
        }
        return PEX_OK;
    }
    if (event == PEX_APP_STOP || event == PEX_DEINIT) {
        stop_all();
        return PEX_OK;
    }
    return PEX_OK;
}
