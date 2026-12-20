/* KM003C Protocol Trigger: PDTEST and QCTEST command parser + async CDC-ACM /
 * vendor-bulk execution.
 *
 * Matches km003c_rp2_webapp/src/proto/proto.c:650-732:
 *   PDTEST: MODE IDLE|SNIFFER|MONITOR|EMARKER | QUERY | CTRL <hex> | DATA <hex>
 *   QCTEST: SELECT QC2|QC3|FCP|AFC|SCP | POLLSEL | TRIGGER | POLL | VOLT <v> | AUTO | EXIT
 */
#include "km003c_trigger.h"

#include <string.h>

/* ---- Portable pure-C string/hex/JSON helpers (host-testable) ------------- */

static int trig_hexval(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

static int trig_eq_ci(const char *a, const char *b) {
    if (!a || !b) { return 0; }
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'a' && ca <= 'z') { ca = (unsigned char)(ca - 32u); }
        if (cb >= 'a' && cb <= 'z') { cb = (unsigned char)(cb - 32u); }
        if (ca != cb) { return 0; }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

static const char *next_tok(const char *p, char *out, size_t cap) {
    p = skip_ws(p);
    size_t n = 0;
    while (p && *p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (n + 1u < cap) {
            out[n++] = *p;
        }
        p++;
    }
    if (cap) {
        out[n] = '\0';
    }
    return p;
}

static int parse_signed_i32(const char *s, int32_t *out) {
    if (!s || !*s) {
        return -1;
    }
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') { s++; }
    if (*s < '0' || *s > '9') {
        return -1;
    }
    int64_t v = 0;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        if (v > 1000000ll) {
            return -1;
        }
        s++;
    }
    if (*s != '\0') {
        return -1;
    }
    int64_t sv = neg ? -v : v;
    if (sv < -20000 || sv > 48000) {
        return -1;
    }
    *out = (int32_t)sv;
    return 0;
}

static int decode_hex_bytes(const char *hex, uint8_t *out, size_t cap, uint8_t *len_out) {
    if (!hex || !*hex) {
        return -1;
    }
    if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        hex += 2;
    }
    size_t n = 0;
    while (*hex) {
        if (*hex == ' ' || *hex == ':' || *hex == '-') {
            hex++;
            continue;
        }
        int hi = trig_hexval(hex[0]);
        int lo = hex[1] ? trig_hexval(hex[1]) : -1;
        if (hi < 0 || lo < 0 || n >= cap) {
            return -1;
        }
        out[n++] = (uint8_t)((hi << 4) | lo);
        hex += 2;
    }
    if (n == 0u) {
        return -1;
    }
    *len_out = (uint8_t)n;
    return 0;
}

/* Minimal freestanding JSON top-level string/int extractor (no pex_json_* dep for host tests) */
static const char *find_json_key(const char *json, const char *key) {
    if (!json || !key) {
        return NULL;
    }
    size_t klen = strlen(key);
    const char *p = json;
    while (*p) {
        if (*p == '"') {
            p++;
            const char *start = p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) { p += 2; }
                else { p++; }
            }
            size_t len = (size_t)(p - start);
            if (*p == '"') { p++; }
            if (len == klen && memcmp(start, key, klen) == 0) {
                p = skip_ws(p);
                if (*p == ':') {
                    return skip_ws(p + 1);
                }
            }
        } else {
            p++;
        }
    }
    return NULL;
}

static int json_get_str(const char *json, const char *key, char *out, size_t cap) {
    const char *v = find_json_key(json, key);
    if (!v || *v != '"' || cap == 0u) {
        return 0;
    }
    v++;
    size_t n = 0;
    while (*v && *v != '"') {
        if (*v == '\\' && v[1]) { v++; }
        if (n + 1u < cap) {
            out[n++] = *v;
        }
        v++;
    }
    out[n] = '\0';
    return *v == '"';
}

static int json_get_i32(const char *json, const char *key, int32_t *out) {
    const char *v = find_json_key(json, key);
    if (!v) {
        return 0;
    }
    char num[16];
    size_t n = 0;
    if (*v == '"') {
        v++;
        while (*v && *v != '"' && n + 1u < sizeof(num)) {
            num[n++] = *v++;
        }
    } else {
        while ((*v == '-' || *v == '+' || (*v >= '0' && *v <= '9')) && n + 1u < sizeof(num)) {
            num[n++] = *v++;
        }
    }
    num[n] = '\0';
    return parse_signed_i32(num, out) == 0;
}

const char *km_pdmode_name(uint8_t mode) {
    if (mode == KM_PDMODE_IDLE)    { return "IDLE"; }
    if (mode == KM_PDMODE_SNIFFER) { return "SNIFFER"; }
    if (mode == KM_PDMODE_MONITOR) { return "MONITOR"; }
    if (mode == KM_PDMODE_EMARKER) { return "EMARKER"; }
    return "UNKNOWN";
}

const char *km_qcproto_name(uint8_t proto) {
    if (proto == KM_QC_QC2) { return "QC2"; }
    if (proto == KM_QC_QC3) { return "QC3"; }
    if (proto == KM_QC_FCP) { return "FCP"; }
    if (proto == KM_QC_AFC) { return "AFC"; }
    if (proto == KM_QC_SCP) { return "SCP"; }
    return "NONE";
}

static int parse_pdtest_ascii(const char *line, km_pdtest_req_t *out) {
    char tok1[20], tok2[140];
    const char *p = next_tok(line, tok1, sizeof(tok1));
    if (trig_eq_ci(tok1, "PDTEST")) {
        p = next_tok(p, tok1, sizeof(tok1));
    }
    if (!tok1[0]) {
        return -1;
    }
    if (trig_eq_ci(tok1, "MODE")) {
        next_tok(p, tok2, sizeof(tok2));
        if (trig_eq_ci(tok2, "IDLE"))         { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_IDLE;    return 0; }
        if (trig_eq_ci(tok2, "SNIFFER"))      { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_SNIFFER; return 0; }
        if (trig_eq_ci(tok2, "MONITOR"))      { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_MONITOR; return 0; }
        if (trig_eq_ci(tok2, "EMARKER"))      { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_EMARKER; return 0; }
        return -1;
    }
    if (trig_eq_ci(tok1, "QUERY")) {
        out->op = KM_PDTEST_QUERY;
        return 0;
    }
    if (trig_eq_ci(tok1, "CTRL") || trig_eq_ci(tok1, "DATA")) {
        next_tok(p, tok2, sizeof(tok2));
        out->op = trig_eq_ci(tok1, "CTRL") ? KM_PDTEST_CTRL : KM_PDTEST_DATA;
        return decode_hex_bytes(tok2, out->data, sizeof(out->data), &out->data_len);
    }
    return -1;
}

int km_trigger_parse_pdtest(const char *input, km_pdtest_req_t *out) {
    if (!input || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    const char *s = skip_ws(input);
    if (*s != '{') {
        return parse_pdtest_ascii(s, out);
    }
    char cmd[160];
    if (json_get_str(s, "cmd", cmd, sizeof(cmd)) && cmd[0]) {
        return parse_pdtest_ascii(cmd, out);
    }
    char op[20] = {0}, arg[140] = {0};
    if (!json_get_str(s, "op", op, sizeof(op)) && !json_get_str(s, "sub", op, sizeof(op))) {
        return -1;
    }
    if (trig_eq_ci(op, "MODE")) {
        if (!json_get_str(s, "mode", arg, sizeof(arg)) && !json_get_str(s, "arg", arg, sizeof(arg))) {
            return -1;
        }
        if (trig_eq_ci(arg, "IDLE"))    { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_IDLE;    return 0; }
        if (trig_eq_ci(arg, "SNIFFER")) { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_SNIFFER; return 0; }
        if (trig_eq_ci(arg, "MONITOR")) { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_MONITOR; return 0; }
        if (trig_eq_ci(arg, "EMARKER")) { out->op = KM_PDTEST_MODE; out->mode = KM_PDMODE_EMARKER; return 0; }
        return -1;
    }
    if (trig_eq_ci(op, "QUERY")) {
        out->op = KM_PDTEST_QUERY;
        return 0;
    }
    if (trig_eq_ci(op, "CTRL") || trig_eq_ci(op, "DATA")) {
        if (!json_get_str(s, "hex", arg, sizeof(arg)) &&
            !json_get_str(s, "data", arg, sizeof(arg)) &&
            !json_get_str(s, "arg", arg, sizeof(arg))) {
            return -1;
        }
        out->op = trig_eq_ci(op, "CTRL") ? KM_PDTEST_CTRL : KM_PDTEST_DATA;
        return decode_hex_bytes(arg, out->data, sizeof(out->data), &out->data_len);
    }
    return -1;
}

static int parse_qc_proto_name(const char *name, uint8_t *proto_out) {
    if (trig_eq_ci(name, "QC2")) { *proto_out = KM_QC_QC2; return 0; }
    if (trig_eq_ci(name, "QC3")) { *proto_out = KM_QC_QC3; return 0; }
    if (trig_eq_ci(name, "FCP")) { *proto_out = KM_QC_FCP; return 0; }
    if (trig_eq_ci(name, "AFC")) { *proto_out = KM_QC_AFC; return 0; }
    if (trig_eq_ci(name, "SCP")) { *proto_out = KM_QC_SCP; return 0; }
    return -1;
}

static int parse_qctest_ascii(const char *line, km_qctest_req_t *out) {
    char tok1[20], tok2[24];
    const char *p = next_tok(line, tok1, sizeof(tok1));
    if (trig_eq_ci(tok1, "QCTEST")) {
        p = next_tok(p, tok1, sizeof(tok1));
    }
    if (!tok1[0]) {
        return -1;
    }
    if (trig_eq_ci(tok1, "SELECT")) {
        next_tok(p, tok2, sizeof(tok2));
        out->op = KM_QCTEST_SELECT;
        return parse_qc_proto_name(tok2, &out->proto);
    }
    if (trig_eq_ci(tok1, "POLLSEL")) { out->op = KM_QCTEST_POLLSEL; return 0; }
    if (trig_eq_ci(tok1, "TRIGGER")) { out->op = KM_QCTEST_TRIGGER; return 0; }
    if (trig_eq_ci(tok1, "POLL"))    { out->op = KM_QCTEST_POLL;    return 0; }
    if (trig_eq_ci(tok1, "AUTO"))    { out->op = KM_QCTEST_AUTO;    return 0; }
    if (trig_eq_ci(tok1, "EXIT"))    { out->op = KM_QCTEST_EXIT;    return 0; }
    if (trig_eq_ci(tok1, "VOLT")) {
        next_tok(p, tok2, sizeof(tok2));
        out->op = KM_QCTEST_VOLT;
        return parse_signed_i32(tok2, &out->value);
    }
    return -1;
}

int km_trigger_parse_qctest(const char *input, km_qctest_req_t *out) {
    if (!input || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    const char *s = skip_ws(input);
    if (*s != '{') {
        return parse_qctest_ascii(s, out);
    }
    char cmd[64];
    if (json_get_str(s, "cmd", cmd, sizeof(cmd)) && cmd[0]) {
        return parse_qctest_ascii(cmd, out);
    }
    char op[20] = {0}, arg[24] = {0};
    if (!json_get_str(s, "op", op, sizeof(op)) && !json_get_str(s, "sub", op, sizeof(op))) {
        return -1;
    }
    if (trig_eq_ci(op, "SELECT")) {
        if (!json_get_str(s, "proto", arg, sizeof(arg)) &&
            !json_get_str(s, "protocol", arg, sizeof(arg)) &&
            !json_get_str(s, "arg", arg, sizeof(arg))) {
            return -1;
        }
        out->op = KM_QCTEST_SELECT;
        return parse_qc_proto_name(arg, &out->proto);
    }
    if (trig_eq_ci(op, "POLLSEL")) { out->op = KM_QCTEST_POLLSEL; return 0; }
    if (trig_eq_ci(op, "TRIGGER")) { out->op = KM_QCTEST_TRIGGER; return 0; }
    if (trig_eq_ci(op, "POLL"))    { out->op = KM_QCTEST_POLL;    return 0; }
    if (trig_eq_ci(op, "AUTO"))    { out->op = KM_QCTEST_AUTO;    return 0; }
    if (trig_eq_ci(op, "EXIT"))    { out->op = KM_QCTEST_EXIT;    return 0; }
    if (trig_eq_ci(op, "VOLT")) {
        out->op = KM_QCTEST_VOLT;
        if (json_get_i32(s, "value", &out->value) ||
            json_get_i32(s, "volt", &out->value) ||
            json_get_i32(s, "mv", &out->value) ||
            json_get_i32(s, "arg", &out->value)) {
            return 0;
        }
        return -1;
    }
    return -1;
}

static size_t append_str(uint8_t *dst, size_t cap, size_t pos, const char *s) {
    while (s && *s && pos < cap) {
        dst[pos++] = (uint8_t)*s++;
    }
    return pos;
}

static size_t append_i32(uint8_t *dst, size_t cap, size_t pos, int32_t v) {
    char tmp[16];
    int n = 0;
    if (v < 0) {
        if (pos < cap) { dst[pos++] = '-'; }
        v = -v;
    }
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < 12) {
            tmp[n++] = (char)('0' + (v % 10));
            v /= 10;
        }
    }
    while (n > 0 && pos < cap) {
        dst[pos++] = (uint8_t)tmp[--n];
    }
    return pos;
}

static size_t append_hex(uint8_t *dst, size_t cap, size_t pos, const uint8_t *b, size_t n) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n && pos + 2u <= cap; i++) {
        dst[pos++] = (uint8_t)hx[b[i] >> 4];
        dst[pos++] = (uint8_t)hx[b[i] & 0x0fu];
    }
    return pos;
}

size_t km_trigger_format_pd_cmd(const km_pdtest_req_t *req, uint8_t *out, size_t cap) {
    if (!req || !out || cap < 8u) {
        return 0;
    }
    size_t pos = 0;
    if (req->op == KM_PDTEST_MODE) {
        if (req->mode == KM_PDMODE_IDLE)         { pos = append_str(out, cap, pos, "pd exit\r\n"); }
        else if (req->mode == KM_PDMODE_SNIFFER) { pos = append_str(out, cap, pos, "pd sniffer\r\n"); }
        else if (req->mode == KM_PDMODE_MONITOR) { pos = append_str(out, cap, pos, "pd monitor\r\n"); }
        else if (req->mode == KM_PDMODE_EMARKER) { pos = append_str(out, cap, pos, "pd emarker\r\n"); }
        else { return 0; }
        return pos;
    }
    if (req->op == KM_PDTEST_QUERY) {
        return append_str(out, cap, 0, "pd query\r\n");
    }
    if (req->op == KM_PDTEST_CTRL || req->op == KM_PDTEST_DATA) {
        if (req->data_len == 0u || req->data_len > KM_TRIG_HEX_MAX) {
            return 0;
        }
        pos = append_str(out, cap, pos, req->op == KM_PDTEST_CTRL ? "pd ctrl " : "pd data ");
        pos = append_hex(out, cap, pos, req->data, req->data_len);
        pos = append_str(out, cap, pos, "\r\n");
        return pos;
    }
    return 0;
}

size_t km_trigger_format_qc_cmd(const km_qctest_req_t *req, uint8_t *out, size_t cap) {
    if (!req || !out || cap < 8u) {
        return 0;
    }
    size_t pos = 0;
    if (req->op == KM_QCTEST_SELECT) {
        if (req->proto < KM_QC_QC2 || req->proto > KM_QC_SCP) {
            return 0;
        }
        pos = append_str(out, cap, pos, "qc select ");
        pos = append_str(out, cap, pos, km_qcproto_name(req->proto));
        pos = append_str(out, cap, pos, "\r\n");
        return pos;
    }
    if (req->op == KM_QCTEST_POLLSEL) { return append_str(out, cap, 0, "qc pollsel\r\n"); }
    if (req->op == KM_QCTEST_TRIGGER) { return append_str(out, cap, 0, "qc trigger\r\n"); }
    if (req->op == KM_QCTEST_POLL)    { return append_str(out, cap, 0, "qc poll\r\n"); }
    if (req->op == KM_QCTEST_AUTO)    { return append_str(out, cap, 0, "qc auto\r\n"); }
    if (req->op == KM_QCTEST_EXIT)    { return append_str(out, cap, 0, "qc exit\r\n"); }
    if (req->op == KM_QCTEST_VOLT) {
        pos = append_str(out, cap, pos, "qc volt ");
        pos = append_i32(out, cap, pos, req->value);
        pos = append_str(out, cap, pos, "\r\n");
        return pos;
    }
    return 0;
}

/* ---- PEX async CDC-ACM + vendor-bulk trigger execution ------------------- */
#ifndef KM003C_HOST_TEST

#include "km003c_internal.h"

enum {
    CDC_ST_CLOSED = 0,
    CDC_ST_LINE_CODING,
    CDC_ST_CTRL_STATE,
    CDC_ST_OPEN,
};

#define CDC_TIMEOUT_MS 1500u

static void cdc_submit_tx(km003c_dev_t *d) {
    km_trig_state_t *t = &d->trig;
    if (!d->has_cdc || t->cdc_state != CDC_ST_OPEN || t->cdc_tx_len == 0u || t->cdc_busy) {
        return;
    }
    t->cdc_gen++;
    t->cdc_busy = 1;
    t->cdc_deadline_us = pex_us() + (uint64_t)CDC_TIMEOUT_MS * 1000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_CDC_OUT, d->slot, t->cdc_gen);
    int rc = pex_usb_xfer(d->handle, d->cdc_ep_out, t->cdc_tx, t->cdc_tx_len, CDC_TIMEOUT_MS, tag);
    if (rc < 0) {
        t->cdc_busy = 0;
        t->cdc_tx_len = 0;
    }
}

static void cdc_submit_rx(km003c_dev_t *d) {
    km_trig_state_t *t = &d->trig;
    if (!d->has_cdc || t->cdc_state != CDC_ST_OPEN || t->cdc_rx_pending) {
        return;
    }
    t->cdc_gen++;
    t->cdc_rx_pending = 1;
    t->cdc_deadline_us = pex_us() + 500000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_CDC_IN, d->slot, t->cdc_gen);
    int rc = pex_usb_xfer(d->handle, d->cdc_ep_in, t->cdc_rx, (uint16_t)sizeof(t->cdc_rx), 500u, tag);
    if (rc < 0) {
        t->cdc_rx_pending = 0;
    }
}

/* Open the KM003C CDC-ACM virtual COM port asynchronously (claim comm+data,
 * SET_LINE_CODING 115200 8N1, SET_CONTROL_LINE_STATE DTR|RTS). */
static int cdc_ensure_open(km003c_dev_t *d) {
    km_trig_state_t *t = &d->trig;
    if (!d->has_cdc) {
        return -1;
    }
    if (t->cdc_state == CDC_ST_OPEN) {
        return 0;
    }
    if (t->cdc_state != CDC_ST_CLOSED) {
        return 0; /* already opening */
    }
    if (!d->cdc_claimed) {
        if (pex_usb_claim_interface(d->handle, d->cdc_comm_itf) < 0) {
            return -1;
        }
        if (d->cdc_data_itf != d->cdc_comm_itf &&
            pex_usb_claim_interface(d->handle, d->cdc_data_itf) < 0) {
            pex_usb_release_interface(d->handle, d->cdc_comm_itf);
            return -1;
        }
        d->cdc_claimed = 1;
    }
    /* CDC SET_LINE_CODING (0x20): 115200 baud, 1 stop bit, no parity, 8 data bits */
    static const uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 };
    pex_usb_setup_t setup;
    setup.bmRequestType = 0x21u; /* Class | Interface | Host-to-Device */
    setup.bRequest = 0x20u;      /* SET_LINE_CODING */
    setup.wValue = 0u;
    setup.wIndex = d->cdc_comm_itf;
    setup.wLength = 7u;
    t->cdc_gen++;
    t->cdc_state = CDC_ST_LINE_CODING;
    t->cdc_deadline_us = pex_us() + (uint64_t)CDC_TIMEOUT_MS * 1000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_CDC_CTRL, d->slot, t->cdc_gen);
    int rc = pex_usb_control_xfer(d->handle, &setup, line_coding, CDC_TIMEOUT_MS, tag);
    if (rc < 0) {
        t->cdc_state = CDC_ST_CLOSED;
        return -1;
    }
    return 0;
}

static int cdc_queue_cmd(km003c_dev_t *d, const uint8_t *cmd, size_t len) {
    km_trig_state_t *t = &d->trig;
    if (!d->has_cdc || len == 0u || len > sizeof(t->cdc_tx)) {
        return -1;
    }
    memcpy(t->cdc_tx, cmd, len);
    t->cdc_tx_len = (uint16_t)len;
    if (cdc_ensure_open(d) < 0) {
        t->cdc_tx_len = 0;
        return -1;
    }
    if (t->cdc_state == CDC_ST_OPEN && !t->cdc_busy) {
        cdc_submit_tx(d);
    }
    return 0;
}

void km003c_trigger_reset(km003c_dev_t *d) {
    memset(&d->trig, 0, sizeof(d->trig));
}

void km003c_trigger_on_usb_event(km003c_dev_t *d, const pex_usb_event_t *ev, const uint8_t *data) {
    km_trig_state_t *t = &d->trig;
    uint8_t kind = km_tag_kind(ev->tag);
    uint16_t gen = km_tag_gen(ev->tag);
    if (gen != t->cdc_gen) {
        return;
    }

    if (kind == TAG_KIND_CDC_CTRL) {
        if (ev->status != PEX_USB_OK) {
            t->cdc_state = CDC_ST_CLOSED;
            t->cdc_tx_len = 0;
            return;
        }
        if (t->cdc_state == CDC_ST_LINE_CODING) {
            /* CDC SET_CONTROL_LINE_STATE (0x22): DTR=1, RTS=1 */
            pex_usb_setup_t setup;
            setup.bmRequestType = 0x21u;
            setup.bRequest = 0x22u;
            setup.wValue = 0x0003u;
            setup.wIndex = d->cdc_comm_itf;
            setup.wLength = 0u;
            t->cdc_gen++;
            t->cdc_state = CDC_ST_CTRL_STATE;
            t->cdc_deadline_us = pex_us() + (uint64_t)CDC_TIMEOUT_MS * 1000ull;
            uintptr_t tag = km_make_tag(TAG_KIND_CDC_CTRL, d->slot, t->cdc_gen);
            if (pex_usb_control_xfer(d->handle, &setup, NULL, CDC_TIMEOUT_MS, tag) < 0) {
                t->cdc_state = CDC_ST_CLOSED;
                t->cdc_tx_len = 0;
            }
            return;
        }
        if (t->cdc_state == CDC_ST_CTRL_STATE) {
            t->cdc_state = CDC_ST_OPEN;
            if (t->cdc_tx_len > 0u) {
                cdc_submit_tx(d);
            }
        }
        return;
    }

    if (kind == TAG_KIND_CDC_OUT) {
        t->cdc_busy = 0;
        t->cdc_tx_len = 0;
        if (ev->status == PEX_USB_OK) {
            cdc_submit_rx(d);
        }
        return;
    }

    if (kind == TAG_KIND_CDC_IN) {
        t->cdc_rx_pending = 0;
        if (ev->status == PEX_USB_OK && ev->actual_len > 0u) {
            const uint8_t *src = data ? data : t->cdc_rx;
            size_t n = ev->actual_len < sizeof(t->last_reply) - 1u ? ev->actual_len : sizeof(t->last_reply) - 1u;
            size_t o = 0;
            for (size_t i = 0; i < n; i++) {
                uint8_t c = src[i];
                if (c >= 0x20u && c <= 0x7eu) {
                    t->last_reply[o++] = (char)c;
                } else if (c == '\r' || c == '\n') {
                    if (o > 0u && t->last_reply[o - 1u] != ' ') {
                        t->last_reply[o++] = ' ';
                    }
                }
            }
            while (o > 0u && t->last_reply[o - 1u] == ' ') {
                o--;
            }
            t->last_reply[o] = '\0';
        }
    }
}

void km003c_trigger_tick(km003c_dev_t *d, uint64_t now_us) {
    km_trig_state_t *t = &d->trig;
    if ((t->cdc_state == CDC_ST_LINE_CODING || t->cdc_state == CDC_ST_CTRL_STATE) &&
        now_us >= t->cdc_deadline_us) {
        t->cdc_state = CDC_ST_CLOSED;
        t->cdc_tx_len = 0;
    }
    if (t->cdc_busy && now_us >= t->cdc_deadline_us) {
        t->cdc_busy = 0;
        t->cdc_tx_len = 0;
    }
    if (t->cdc_rx_pending && now_us >= t->cdc_deadline_us) {
        t->cdc_rx_pending = 0;
    }
}

int km003c_trigger_cmd_pdtest(km003c_dev_t *d, const char *params_json, char *out_json, size_t out_cap) {
    if (!d || d->is_boot || d->st != KM_ST_READY) {
        return km003c_write_err_json(out_json, out_cap, "meter not ready for PDTEST");
    }
    km_pdtest_req_t req;
    if (km_trigger_parse_pdtest(params_json, &req) != 0) {
        return km003c_write_err_json(out_json, out_cap, "PDTEST MODE IDLE|SNIFFER|MONITOR|EMARKER | QUERY | CTRL <hex> | DATA <hex>");
    }

    km_trig_state_t *t = &d->trig;
    int cdc_sent = 0;

    if (req.op == KM_PDTEST_MODE) {
        t->pd_mode = req.mode;
        if (req.mode == KM_PDMODE_IDLE) {
            km003c_set_pd_wanted(d, 0);
        } else {
            km003c_set_pd_wanted(d, 1);
        }
        uint8_t cmd[64];
        size_t n = km_trigger_format_pd_cmd(&req, cmd, sizeof(cmd));
        if (n > 0u && d->has_cdc && (req.mode == KM_PDMODE_MONITOR || req.mode == KM_PDMODE_EMARKER || req.mode == KM_PDMODE_IDLE)) {
            cdc_sent = (cdc_queue_cmd(d, cmd, n) == 0);
        }
        pex_jw_t w;
        pex_jw_init(&w, out_json, out_cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_str(&w, "op", "MODE");
        pex_jw_str(&w, "mode", km_pdmode_name(t->pd_mode));
        pex_jw_bool(&w, "pd_on", req.mode != KM_PDMODE_IDLE);
        pex_jw_bool(&w, "cdc_sent", cdc_sent);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (req.op == KM_PDTEST_QUERY) {
        uint8_t cmd[32];
        size_t n = km_trigger_format_pd_cmd(&req, cmd, sizeof(cmd));
        if (n > 0u && d->has_cdc && t->cdc_state == CDC_ST_OPEN && !t->cdc_busy) {
            cdc_sent = (cdc_queue_cmd(d, cmd, n) == 0);
        }
        pex_jw_t w;
        pex_jw_init(&w, out_json, out_cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_str(&w, "op", "QUERY");
        pex_jw_str(&w, "mode", km_pdmode_name(t->pd_mode));
        pex_jw_bool(&w, "pd_on", d->pd_on);
        pex_jw_bool(&w, "cdc_avail", d->has_cdc);
        pex_jw_bool(&w, "cdc_open", t->cdc_state == CDC_ST_OPEN);
        pex_jw_str(&w, "reply", t->last_reply);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    /* KM_PDTEST_CTRL or KM_PDTEST_DATA */
    if (!d->has_cdc) {
        return km003c_write_err_json(out_json, out_cap, "KM003C CDC trigger interface not present");
    }
    uint8_t cmd[160];
    size_t n = km_trigger_format_pd_cmd(&req, cmd, sizeof(cmd));
    if (n == 0u || cdc_queue_cmd(d, cmd, n) != 0) {
        return km003c_write_err_json(out_json, out_cap, "failed to send PDTEST frame on CDC");
    }
    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_str(&w, "op", req.op == KM_PDTEST_CTRL ? "CTRL" : "DATA");
    pex_jw_int(&w, "len", req.data_len);
    pex_jw_hex(&w, "data", req.data, req.data_len);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

int km003c_trigger_cmd_qctest(km003c_dev_t *d, const char *params_json, char *out_json, size_t out_cap) {
    if (!d || d->is_boot || d->st != KM_ST_READY) {
        return km003c_write_err_json(out_json, out_cap, "meter not ready for QCTEST");
    }
    km_qctest_req_t req;
    if (km_trigger_parse_qctest(params_json, &req) != 0) {
        return km003c_write_err_json(out_json, out_cap, "QCTEST SELECT QC2|QC3|FCP|AFC|SCP | POLLSEL | TRIGGER | POLL | VOLT <v> | AUTO | EXIT");
    }

    km_trig_state_t *t = &d->trig;

    if (req.op == KM_QCTEST_POLLSEL) {
        pex_jw_t w;
        pex_jw_init(&w, out_json, out_cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_str(&w, "op", "POLLSEL");
        pex_jw_str(&w, "proto", km_qcproto_name(t->qc_proto));
        pex_jw_bool(&w, "cdc_avail", d->has_cdc);
        pex_jw_str(&w, "reply", t->last_reply);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (req.op == KM_QCTEST_POLL) {
        pex_jw_t w;
        pex_jw_init(&w, out_json, out_cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_str(&w, "op", "POLL");
        pex_jw_str(&w, "proto", km_qcproto_name(t->qc_proto));
        pex_jw_bool(&w, "active", t->qc_active);
        pex_jw_int(&w, "target_mv", t->qc_target_mv);
        pex_jw_int(&w, "vbus_uv", d->last_vbus_uv);
        pex_jw_int(&w, "ibus_ua", d->last_ibus_ua);
        pex_jw_str(&w, "reply", t->last_reply);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (req.op == KM_QCTEST_TRIGGER && t->qc_proto == KM_QC_NONE) {
        return km003c_write_err_json(out_json, out_cap, "QCTEST SELECT a protocol before TRIGGER");
    }

    if (!d->has_cdc) {
        return km003c_write_err_json(out_json, out_cap, "KM003C CDC trigger interface not present");
    }

    uint8_t cmd[48];
    size_t n = km_trigger_format_qc_cmd(&req, cmd, sizeof(cmd));
    if (n == 0u || cdc_queue_cmd(d, cmd, n) != 0) {
        return km003c_write_err_json(out_json, out_cap, "failed to send QCTEST command on CDC");
    }

    if (req.op == KM_QCTEST_SELECT) {
        t->qc_proto = req.proto;
    } else if (req.op == KM_QCTEST_TRIGGER) {
        t->qc_active = 1;
    } else if (req.op == KM_QCTEST_VOLT) {
        t->qc_target_mv = req.value;
    } else if (req.op == KM_QCTEST_EXIT) {
        t->qc_active = 0;
        t->qc_proto = KM_QC_NONE;
        t->qc_target_mv = 0;
    }

    const char *op_name = "EXIT";
    if (req.op == KM_QCTEST_SELECT)       { op_name = "SELECT"; }
    else if (req.op == KM_QCTEST_TRIGGER) { op_name = "TRIGGER"; }
    else if (req.op == KM_QCTEST_VOLT)    { op_name = "VOLT"; }
    else if (req.op == KM_QCTEST_AUTO)    { op_name = "AUTO"; }

    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_str(&w, "op", op_name);
    pex_jw_str(&w, "proto", km_qcproto_name(t->qc_proto));
    pex_jw_bool(&w, "active", t->qc_active);
    pex_jw_int(&w, "target_mv", t->qc_target_mv);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

#endif /* !KM003C_HOST_TEST */
