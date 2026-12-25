/* Host checks for the pure driver code. The module's anker_tlv_emit goes
 * through the codec host group; here it is anker_tlv_build_payload. */
#include "codec/anker_tlv.h"
#include "crypto/ghash.h"
#include "anker_adv.h"
#include "anker_wire.h"
#include "anker_models.h"
#include "pinecil_live.h"
#include <stdio.h>
#include <string.h>

static int g_fail;

static void expect(int cond, const char *msg) {
    if (cond) { return; }
    fprintf(stderr, "FAIL %s\n", msg);
    g_fail++;
}

int anker_tlv_emit(const anker_item *it, size_t n, uint8_t *out, size_t cap) {
    anker_tlv_spec_t sp[12];
    if (!it || !out || n > 12) { return -1; }
    memset(sp, 0, sizeof sp);
    for (size_t i = 0; i < n; i++) {
        sp[i].tag = it[i].tag;
        sp[i].enc = (anker_enc_t)it[i].enc;
        sp[i].type_byte = it[i].type_byte;
        sp[i].ival = it[i].ival;
        sp[i].fval = 0;
        sp[i].data = it[i].data;
        sp[i].data_len = it[i].data_len;
    }
    return anker_tlv_build_payload(sp, n, out, cap);
}

static void hex_dump(const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) { fprintf(stderr, "%02x", p[i]); }
    fputc('\n', stderr);
}

static int adv_ok(const uint8_t *mfg, size_t n, const uint8_t addr[6], int ff09, anker_adv_t *a) {
    const char *why = NULL;
    int rc = anker_adv_identify(mfg, n, addr, ff09, a, &why);
    if (!rc) { fprintf(stderr, "  adv: %s\n", why ? why : "?"); }
    return rc;
}

static void test_adv(void) {
    uint8_t addr[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    uint8_t v1[16] = {
        0xff, 0xff, 0x01, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x02, 0xb1, 0x05, 'A', 'B', 'C', 0x04
    };
    anker_adv_t a;
    expect(adv_ok(v1, sizeof v1, addr, 1, &a), "v1 identify");
    expect(a.version == 1 && a.bound && a.gcm_hint, "v1 fields");
    expect(strcmp(a.product_type, "B105") == 0 && strcmp(a.sku, "ABC") == 0, "v1 type and sku");

    expect(!anker_adv_identify(v1, 8, addr, 1, &a, NULL), "short payload");
    uint8_t badco[16];
    memcpy(badco, v1, sizeof v1);
    badco[0] = 0x00;
    expect(!anker_adv_identify(badco, sizeof badco, addr, 1, &a, NULL), "wrong company");
    uint8_t other[6] = { 1, 2, 3, 4, 5, 6 };
    expect(!anker_adv_identify(v1, sizeof v1, other, 1, &a, NULL), "mac mismatch");
    expect(!anker_adv_identify(v1, sizeof v1, addr, 0, &a, NULL), "missing ff09");

    /* v2 sku is 4 bytes. Capability is the byte after it, so DJW6's '6'
     * (0x36, GCM bit set) is not the capability. */
    uint8_t v2[17] = {
        0xff, 0xff, 0x02, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x01, 0xb4, 0x05,
        'D', 'J', 'W', '6', 0x00
    };
    expect(adv_ok(v2, sizeof v2, addr, 1, &a), "v2 identify");
    expect(a.version == 2 && strcmp(a.sku, "DJW6") == 0, "v2 sku DJW6");
    expect(a.gcm_hint == 0 && a.capability == 0, "v2 gcm hint stays clear");
}

static void test_country(void) {
    const char *cc = anker_country("A1761", "5YX");
    expect(cc && strcmp(cc, "us") == 0, "country 5YX");
    expect(anker_country("A2687", "DJW6") == NULL, "DJW6 has no country row");
}

static void test_keystream(void) {
    const uint8_t *ks = anker_keystream();
    expect(ks[0] == 0xab && ks[1] == 0x86 && ks[2] == 0x3f && ks[3] == 0xd2, "keystream head");
    anker_set_ghash(ghash_aad_ct);
    uint8_t pt[4] = { 1, 2, 3, 4 };
    uint8_t ct[80];
    int n = anker_neg_encrypt(pt, 4, ct, sizeof ct);
    expect(n == 20, "neg encrypt length");
    uint8_t back[8];
    int m = anker_neg_decrypt(ct, (size_t)n, back, sizeof back);
    expect(m == 4 && memcmp(back, pt, 4) == 0, "neg round trip");
    expect(anker_neg_encrypt(pt, 68, ct, sizeof ct) < 0, "keystream refuses n > 67");
}

static void test_setter_bytes(void) {
    const anker_setter *s = anker_setter_by_name(ANKER_MODEL_A1761, "ac_charge_power_w");
    expect(s && s->opcode == 0x0044 && s->fe == ANKER_FE_TYPED, "700 W setter shape");
    anker_val v;
    memset(&v, 0, sizeof v);
    v.is_int = 1;
    v.i = 700;
    anker_job job;
    const char *err = NULL;
    expect(s && anker_setter_check(s, &v, &job, &err) == 0, "700 W accepted");
    uint8_t out[32];
    int n = anker_setter_payload(&job, 0x01020304u, out, sizeof out);
    static const uint8_t want[] = {
        0xa1, 0x01, 0x21, 0xa2, 0x03, 0x02, 0xbc, 0x02, 0xfe, 0x05, 0x03, 0x04, 0x03, 0x02, 0x01
    };
    if (n != (int)sizeof want || memcmp(out, want, sizeof want) != 0) {
        fprintf(stderr, "FAIL 700 W payload (%d)\n", n);
        if (n > 0) { hex_dump(out, n); }
        g_fail++;
    }

    n = anker_history_request(0, 0x01020304u, out, sizeof out);
    static const uint8_t hist[] = {
        0xa1, 0x01, 0x21, 0xa2, 0x02, 0x01, 0x00, 0xfe, 0x04, 0x04, 0x03, 0x02, 0x01
    };
    if (n != (int)sizeof hist || memcmp(out, hist, sizeof hist) != 0) {
        fprintf(stderr, "FAIL history request (%d)\n", n);
        if (n > 0) { hex_dump(out, n); }
        g_fail++;
    }
}

static void test_checks(void) {
    const anker_setter *s = anker_setter_by_name(ANKER_MODEL_A2687, "custom_mode");
    anker_val v;
    memset(&v, 0, sizeof v);
    v.is_obj = 1;
    v.have_c1 = v.have_c2 = v.have_c3 = 1;
    v.c1 = 150;
    v.c2 = 15;
    v.c3 = 0;
    anker_job job;
    const char *err = NULL;
    expect(s && anker_setter_check(s, &v, &job, &err) != 0, "150+15+0 exceeds 160 W");
    v.c1 = 140;
    expect(anker_setter_check(s, &v, &job, &err) == 0, "140+15+0 is inside 160 W");

    s = anker_setter_by_name(ANKER_MODEL_A2687, "protocols");
    memset(&v, 0, sizeof v);
    v.is_obj = 1;
    v.have_c1 = v.have_c2 = v.have_c3 = 1;
    v.c1 = 0x3c;
    expect(s && anker_setter_check(s, &v, &job, &err) != 0, "four PD bits refused");
    v.c1 = 0x1c;
    expect(anker_setter_check(s, &v, &job, &err) == 0, "three PD bits accepted");
}

typedef struct {
    const uint8_t *body;
    size_t n, off;
} walk_t;

typedef struct {
    int have_ac;
    int64_t ac_w;
    int have_c1;
    double c1_w;
    int have_cps, cps;
    int have_sac, sac;
    int have_pm, pm;
} got_t;

static int next_host(void *st, anker_in *item) {
    walk_t *w = st;
    anker_tlv_item_t it;
    int nx = anker_tlv_next(w->body, w->n, w->off, &it);
    if (nx < 0) { return 0; }
    w->off = (size_t)nx;
    memset(item, 0, sizeof *item);
    item->tag = it.tag;
    item->raw = anker_tlv_raw(&it, w->body);
    item->raw_len = anker_tlv_raw_len(&it);
    if (it.val_len) {
        item->val = w->body + it.val_off;
        item->val_len = it.val_len;
    }
    if (it.type == ANKER_TLV_U8 || it.type == ANKER_TLV_U16 || it.type == ANKER_TLV_U32) {
        item->has_num = 1;
        item->ival = it.ival;
    }
    return 1;
}

static void eg_str(void *c, const char *k, const char *v) { (void)c; (void)k; (void)v; }
static void eg_i64(void *c, const char *k, int64_t v) {
    got_t *g = c;
    if (k && strcmp(k, "ac_output_power_w") == 0) { g->have_ac = 1; g->ac_w = v; }
    if (k && strcmp(k, "car_power_saving") == 0) { g->have_cps = 1; g->cps = (int)v; }
    if (k && strcmp(k, "smart_ac_output") == 0) { g->have_sac = 1; g->sac = (int)v; }
    if (k && strcmp(k, "output_port_memory") == 0) { g->have_pm = 1; g->pm = (int)v; }
}
static void eg_num(void *c, const char *k, double v) {
    got_t *g = c;
    if (k && strcmp(k, "c1_w") == 0) { g->have_c1 = 1; g->c1_w = v; }
}
static void eg_bool(void *c, const char *k, int v) { (void)c; (void)k; (void)v; }
static void eg_obj(void *c, const char *k) { (void)c; (void)k; }
static void eg_end(void *c) { (void)c; }

static void test_decode(void) {
    anker_tlv_spec_t sp;
    memset(&sp, 0, sizeof sp);
    sp.tag = 0xa6;
    sp.enc = ANKER_ENC_U16;
    sp.type_byte = -1;
    sp.ival = 250;
    uint8_t body[32];
    int n = anker_tlv_build_payload(&sp, 1, body, sizeof body);
    expect(n > 0, "a6 built");
    walk_t w = { body, (size_t)n, 0 };
    got_t g;
    memset(&g, 0, sizeof g);
    anker_emit em = { &g, eg_str, eg_i64, eg_num, eg_bool, eg_obj, eg_end, NULL };
    expect(anker_decode(ANKER_MODEL_A1761, next_host, &w, 0, &em, NULL) == 0, "a1761 decode");
    expect(g.have_ac && g.ac_w == 250, "a6 is ac_output_power_w");

    /* A1761 f7 (output_port_memory) & f8 (car_power_saving, smart_ac_output) */
    uint8_t f8_val[6] = { 0x02, 0x01, 0x01, 0x01, 0x00, 0x01 };
    anker_tlv_spec_t sp2[2];
    memset(sp2, 0, sizeof sp2);
    sp2[0].tag = 0xf7; sp2[0].enc = ANKER_ENC_U32; sp2[0].type_byte = -1; sp2[0].ival = 1;
    sp2[1].tag = 0xf8; sp2[1].enc = ANKER_ENC_BYTES; sp2[1].type_byte = -1; sp2[1].data = f8_val; sp2[1].data_len = 6;
    n = anker_tlv_build_payload(sp2, 2, body, sizeof body);
    expect(n > 0, "f7+f8 built");
    w.body = body; w.n = (size_t)n; w.off = 0;
    memset(&g, 0, sizeof g);
    expect(anker_decode(ANKER_MODEL_A1761, next_host, &w, 0, &em, NULL) == 0, "a1761 f7/f8 decode");
    expect(g.have_pm && g.pm == 1, "f7 bit 0 -> output_port_memory=1");
    expect(g.have_cps && g.cps == 1, "f8[0]==2 -> car_power_saving=1");
    expect(g.have_sac && g.sac == 0, "f8[1]==1 -> smart_ac_output=0");

    /* Verify newly added A1761 setters exist with expected opcodes */
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "ultra_fast_charging")->opcode == 0x005E, "0x005E setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "car_power_saving")->opcode == 0x0076, "0x0076 setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "smart_ac_output")->opcode == 0x0077, "0x0077 setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "output_port_memory")->opcode == 0x0079, "0x0079 setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "device_timeout_min")->opcode == 0x0045, "0x0045 setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "screen_timeout_s")->opcode == 0x0046, "0x0046 setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "lcd_brightness")->opcode == 0x004C, "0x004C setter");
    expect(anker_setter_by_name(ANKER_MODEL_A1761, "temp_unit")->opcode == 0x0050, "0x0050 setter");

    uint8_t port[7] = { 1, 0x10, 0x27, 0x00, 0x00, 0xdc, 0x05 };
    memset(&sp, 0, sizeof sp);
    sp.tag = 0xa5;
    sp.enc = ANKER_ENC_BYTES;
    sp.type_byte = -1;
    sp.data = port;
    sp.data_len = 7;
    n = anker_tlv_build_payload(&sp, 1, body, sizeof body);
    expect(n > 0, "port power built");
    w.body = body;
    w.n = (size_t)n;
    w.off = 0;
    memset(&g, 0, sizeof g);
    expect(anker_decode(ANKER_MODEL_A2687, next_host, &w, 0, &em, NULL) == 0, "a2687 decode");
    expect(g.have_c1 && g.c1_w > 14.9 && g.c1_w < 15.1, "c1_w from port power");
}

static void test_pinecil(void) {
    uint8_t b[56];
    memset(b, 0, sizeof b);
    b[8] = 50;
    b[48] = 1;
    pinecil_live_t t;
    expect(pinecil_decode(b, 56, &t) == 1, "pinecil decode");
    expect(t.input_v == 5.0, "input_v is raw/10");
    expect(pinecil_mode_name(t.mode) && strcmp(pinecil_mode_name(t.mode), "soldering") == 0, "mode name");
    expect(pinecil_decode(b, 55, &t) == 0, "short live rejected");
}

typedef struct {
    char keys[32][32];
    int nkeys;
    int depth;
    double c1_w;
    int have_c1_w;
    int64_t backlight;
    int have_backlight;
} rec_t;

static void rec_add(rec_t *r, const char *k) {
    if (r->depth == 0 && k && r->nkeys < 32) {
        size_t n = strlen(k);
        if (n >= sizeof r->keys[0]) { n = sizeof r->keys[0] - 1; }
        memcpy(r->keys[r->nkeys], k, n);
        r->keys[r->nkeys][n] = 0;
        r->nkeys++;
    }
}

static int rec_has(const rec_t *r, const char *k) {
    for (int i = 0; i < r->nkeys; i++) {
        if (strcmp(r->keys[i], k) == 0) { return 1; }
    }
    return 0;
}

static void er_str(void *c, const char *k, const char *v) { (void)v; rec_add(c, k); }
static void er_i64(void *c, const char *k, int64_t v) {
    rec_t *r = c;
    rec_add(r, k);
    if (r->depth == 0 && k && strcmp(k, "backlight_pct") == 0) {
        r->have_backlight = 1;
        r->backlight = v;
    }
}
static void er_num(void *c, const char *k, double v) {
    rec_t *r = c;
    rec_add(r, k);
    if (r->depth == 0 && k && strcmp(k, "c1_w") == 0) {
        r->have_c1_w = 1;
        r->c1_w = v;
    }
}
static void er_bool(void *c, const char *k, int v) { (void)v; rec_add(c, k); }
static void er_obj(void *c, const char *k) {
    rec_t *r = c;
    rec_add(r, k);
    r->depth++;
}
static void er_end(void *c) {
    rec_t *r = c;
    if (r->depth > 0) { r->depth--; }
}

static void pack_port(uint8_t out[7], uint8_t chg, uint16_t mv, uint16_t ma, uint16_t cw) {
    out[0] = chg;
    out[1] = (uint8_t)(mv & 0xff);
    out[2] = (uint8_t)(mv >> 8);
    out[3] = (uint8_t)(ma & 0xff);
    out[4] = (uint8_t)(ma >> 8);
    out[5] = (uint8_t)(cw & 0xff);
    out[6] = (uint8_t)(cw >> 8);
}

static int build_a2687_sample(uint8_t *buf, size_t cap,
                              const uint8_t p1[7], const uint8_t p2[7],
                              uint8_t backlight, uint32_t ts) {
    static const uint8_t ctl[12] = { 1, 1, 0x58, 0x02, 0, 0, 0x2c, 0x01, 0, 0, 2, 7 };
    static const uint8_t ss[10] = { 0x81, 0x03, 1, 0, 0, 0, 2, 0, 0, 0 };
    anker_tlv_spec_t sp[6];
    memset(sp, 0, sizeof sp);
    sp[0].tag = 0xa5; sp[0].enc = ANKER_ENC_BYTES; sp[0].type_byte = -1; sp[0].data = p1; sp[0].data_len = 7;
    sp[1].tag = 0xa6; sp[1].enc = ANKER_ENC_BYTES; sp[1].type_byte = -1; sp[1].data = p2; sp[1].data_len = 7;
    sp[2].tag = 0xac; sp[2].enc = ANKER_ENC_BYTES; sp[2].type_byte = -1; sp[2].data = ctl; sp[2].data_len = 12;
    sp[3].tag = 0xe1; sp[3].enc = ANKER_ENC_BYTES; sp[3].type_byte = -1; sp[3].data = ss; sp[3].data_len = 10;
    sp[4].tag = 0xa9; sp[4].enc = ANKER_ENC_U8;    sp[4].type_byte = -1; sp[4].ival = backlight;
    sp[5].tag = 0xfe; sp[5].enc = ANKER_ENC_U32;   sp[5].type_byte = -1; sp[5].ival = ts;
    return anker_tlv_build_payload(sp, 6, buf, cap);
}

static int keep_only_tag(void *ctx, const anker_in *in) {
    uint8_t want = *(const uint8_t *)ctx;
    return in->tag == want;
}

static int keep_none(void *ctx, const anker_in *in) {
    (void)ctx; (void)in;
    return 0;
}

typedef struct {
    int model_id;
    const uint8_t *prev;
    size_t prev_len;
    int allow_suppress;
} delta_test_ctx_t;

static int keep_delta(void *ctx, const anker_in *in) {
    const delta_test_ctx_t *dc = ctx;
    return anker_delta_classify(dc->model_id, dc->prev, dc->prev_len,
                                in, dc->allow_suppress, NULL) == ANKER_DELTA_EMIT;
}

static void test_decode_filtered(void) {
    uint8_t p1[7], p2[7], body[128];
    pack_port(p1, 1, 20000, 750, 1500);
    pack_port(p2, 1, 9000, 2000, 1800);
    int n = build_a2687_sample(body, sizeof body, p1, p2, 75, 1000);
    expect(n > 0, "a2687 sample built");

    rec_t r;
    anker_emit em = { &r, er_str, er_i64, er_num, er_bool, er_obj, er_end, NULL };

    /* Full decode (backwards-compatible wrapper) emits all fields + derived fields. */
    memset(&r, 0, sizeof r);
    walk_t w = { body, (size_t)n, 0 };
    int cnt = 0;
    expect(anker_decode(ANKER_MODEL_A2687, next_host, &w, 0, &em, &cnt) == 0, "full a2687 decode");
    expect(cnt == 6, "full decode tlv_count");
    expect(rec_has(&r, "c1_power") && rec_has(&r, "c1_w"), "full has c1_power + c1_w");
    expect(rec_has(&r, "c2_power") && rec_has(&r, "c2_w"), "full has c2_power + c2_w");
    expect(rec_has(&r, "c1_control") && rec_has(&r, "c1_on") && rec_has(&r, "c1_timer_s") && rec_has(&r, "c1_timer_remain_s"), "full has c1_control + derived");
    expect(rec_has(&r, "screensaver") && rec_has(&r, "screensaver_enabled"), "full has screensaver + derived");

    /* Filtered: keep only 0xa5 -> emits c1_power + c1_w ONLY. */
    uint8_t want = 0xa5;
    memset(&r, 0, sizeof r);
    w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_only_tag, &want, &em, NULL) == 0, "filtered 0xa5");
    expect(r.nkeys == 2 && rec_has(&r, "c1_power") && rec_has(&r, "c1_w"), "only c1_power + c1_w emitted");
    expect(!rec_has(&r, "c2_w") && !rec_has(&r, "c1_on") && !rec_has(&r, "screensaver_enabled"), "no unrelated derived keys");

    /* Filtered: keep only 0xac -> emits c1_control + c1_on + c1_timer_* ONLY. */
    want = 0xac;
    memset(&r, 0, sizeof r);
    w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_only_tag, &want, &em, NULL) == 0, "filtered 0xac");
    expect(r.nkeys == 4 && rec_has(&r, "c1_control") && rec_has(&r, "c1_on")
           && rec_has(&r, "c1_timer_s") && rec_has(&r, "c1_timer_remain_s"), "only c1_control + derived");

    /* Filtered: keep only 0xe1 -> emits screensaver + screensaver_enabled ONLY. */
    want = 0xe1;
    memset(&r, 0, sizeof r);
    w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_only_tag, &want, &em, NULL) == 0, "filtered 0xe1");
    expect(r.nkeys == 2 && rec_has(&r, "screensaver") && rec_has(&r, "screensaver_enabled"), "only screensaver + derived");

    /* Filtered: keep none -> emits 0 keys. */
    memset(&r, 0, sizeof r);
    w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_none, NULL, &em, NULL) == 0, "filtered none");
    expect(r.nkeys == 0, "zero keys when all filtered");
}

static void test_delta_unchanged_and_c1_only(void) {
    uint8_t p1[7], p2[7], prev[128], cur[128];
    pack_port(p1, 1, 20000, 750, 1500);
    pack_port(p2, 1, 9000, 2000, 1800);
    int pn = build_a2687_sample(prev, sizeof prev, p1, p2, 75, 1000);
    int cn = build_a2687_sample(cur, sizeof cur, p1, p2, 75, 1001); /* only 0xfe timestamp changed */
    expect(pn > 0 && cn > 0, "delta samples built");

    rec_t r;
    anker_emit em = { &r, er_str, er_i64, er_num, er_bool, er_obj, er_end, NULL };
    delta_test_ctx_t dc = { ANKER_MODEL_A2687, prev, (size_t)pn, 1 };

    /* Unchanged except 0xfe -> 0 emitted keys. */
    memset(&r, 0, sizeof r);
    walk_t w = { cur, (size_t)cn, 0 };
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL) == 0, "unchanged delta decode");
    expect(r.nkeys == 0, "unchanged report emits 0 keys");

    /* Changed c1_power (15 W -> 25 W) -> emits c1_power + c1_w ONLY. */
    pack_port(p1, 1, 20000, 1250, 2500);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 75, 1002);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL) == 0, "c1 changed decode");
    expect(r.nkeys == 2 && rec_has(&r, "c1_power") && rec_has(&r, "c1_w"), "changed c1_power emits c1_power + c1_w only");
    expect(r.have_c1_w && r.c1_w > 24.9 && r.c1_w < 25.1, "c1_w updated to 25.0");
}

static void test_deadband_a2687_antidrift(void) {
    uint8_t p1[7], p2[7], last[128], cur[128], merged[128];
    pack_port(p1, 1, 20000, 500, 1000); /* 10.00 W */
    pack_port(p2, 1, 9000, 1000, 900);  /* 9.00 W */
    int ln = build_a2687_sample(last, sizeof last, p1, p2, 75, 100);
    expect(ln > 0, "antidrift base built");

    rec_t r;
    anker_emit em = { &r, er_str, er_i64, er_num, er_bool, er_obj, er_end, NULL };

    /* Step 1: +0.20 W, +50 mV, +20 mA -> suppressed. */
    pack_port(p1, 1, 20050, 520, 1020);
    int cn = build_a2687_sample(cur, sizeof cur, p1, p2, 75, 101);
    delta_test_ctx_t dc = { ANKER_MODEL_A2687, last, (size_t)ln, 1 };
    memset(&r, 0, sizeof r);
    walk_t w = { cur, (size_t)cn, 0 };
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL) == 0, "step1 decode");
    expect(r.nkeys == 0, "step1 small power delta suppressed");

    /* Step 2: +0.40 W from base (still < 0.50 W), PLUS backlight changed 75 -> 80.
     * Must emit backlight_pct ONLY, and merge must update backlight_pct while
     * PRESERVING c1_power at 1000 cW (anti-drift!). */
    pack_port(p1, 1, 20080, 540, 1040);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 102);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL) == 0, "step2 decode");
    expect(r.nkeys == 1 && rec_has(&r, "backlight_pct") && r.backlight == 80, "step2 emits backlight_pct only");

    size_t ml = anker_delta_merge(ANKER_MODEL_A2687, last, (size_t)ln, cur, (size_t)cn, merged, sizeof merged, 1);
    expect(ml > 0 && ml <= sizeof last, "step2 merge ok");
    memcpy(last, merged, ml);
    ln = (int)ml;

    const uint8_t *old_raw = NULL;
    uint16_t old_len = 0;
    expect(anker_tlv_find_prev(last, (size_t)ln, 0xa5, &old_raw, &old_len) && old_len == 8, "find prev 0xa5");
    uint16_t kept_cw = (uint16_t)(old_raw[6] | (old_raw[7] << 8));
    expect(kept_cw == 1000, "anti-drift preserved 1000 cW in last_body");
    expect(anker_tlv_find_prev(last, (size_t)ln, 0xa9, &old_raw, &old_len) && old_len == 2 && old_raw[1] == 80,
           "merge updated backlight_pct to 80");

    /* Step 3: +0.60 W from preserved 1000 cW (1060 cW) -> crosses 50 cW threshold and emits! */
    pack_port(p1, 1, 20100, 560, 1060);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 103);
    dc.prev = last; dc.prev_len = (size_t)ln;
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    expect(anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL) == 0, "step3 decode");
    expect(r.nkeys == 2 && rec_has(&r, "c1_power") && rec_has(&r, "c1_w"), "step3 crosses deadband and emits");
    expect(r.have_c1_w && r.c1_w > 10.59 && r.c1_w < 10.61, "step3 c1_w is 10.60 W");

    ml = anker_delta_merge(ANKER_MODEL_A2687, last, (size_t)ln, cur, (size_t)cn, merged, sizeof merged, 1);
    memcpy(last, merged, ml);
    ln = (int)ml;
    expect(anker_tlv_find_prev(last, (size_t)ln, 0xa5, &old_raw, &old_len) && old_len == 8, "find updated 0xa5");
    kept_cw = (uint16_t)(old_raw[6] | (old_raw[7] << 8));
    expect(kept_cw == 1060, "last_body updated to 1060 cW after emit");

    /* Immediate emit: charging bit flips even with tiny/zero cw change. */
    pack_port(p1, 0, 20100, 560, 1060);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 104);
    dc.prev = last; dc.prev_len = (size_t)ln; dc.allow_suppress = 1;
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "c1_power"), "charging bit change emits immediately");

    /* Immediate emit: mv >= 250 mV or ma >= 100 mA. */
    pack_port(p1, 1, 20350, 560, 1060);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 105);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "c1_power"), "250 mV change emits immediately");

    pack_port(p1, 1, 20100, 660, 1060);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 106);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "c1_power"), "100 mA change emits immediately");

    /* Immediate emit: 0 <-> nonzero cw even when |dw| < 50. */
    pack_port(p1, 1, 5000, 10, 10);
    ln = build_a2687_sample(last, sizeof last, p1, p2, 80, 107);
    pack_port(p1, 1, 5000, 10, 0);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 108);
    dc.prev = last; dc.prev_len = (size_t)ln; dc.allow_suppress = 1;
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "c1_power"), "nonzero->0 cw emits immediately");

    /* 0 -> nonzero cw. */
    dc.prev = cur; dc.prev_len = (size_t)cn;
    memset(&r, 0, sizeof r);
    w.body = last; w.n = (size_t)ln; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "c1_power"), "0->nonzero cw emits immediately");

    /* 5 s ceiling expiry (allow_suppress = 0) flushes small change. */
    pack_port(p1, 1, 5000, 10, 15);
    cn = build_a2687_sample(cur, sizeof cur, p1, p2, 80, 109);
    dc.prev = last; dc.prev_len = (size_t)ln; dc.allow_suppress = 0;
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A2687, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "c1_power"), "ceiling expiry flushes small power delta");
}

static int build_a1761_sample(uint8_t *buf, size_t cap,
                              uint16_t ac_out, uint16_t solar,
                              uint8_t batt, uint16_t chg_lim, uint8_t ac_en) {
    anker_tlv_spec_t sp[5];
    memset(sp, 0, sizeof sp);
    sp[0].tag = 0xa6; sp[0].enc = ANKER_ENC_U16; sp[0].type_byte = -1; sp[0].ival = ac_out;
    sp[1].tag = 0xae; sp[1].enc = ANKER_ENC_U16; sp[1].type_byte = -1; sp[1].ival = solar;
    sp[2].tag = 0xc1; sp[2].enc = ANKER_ENC_U8;  sp[2].type_byte = -1; sp[2].ival = batt;
    sp[3].tag = 0xd1; sp[3].enc = ANKER_ENC_U16; sp[3].type_byte = -1; sp[3].ival = chg_lim;
    sp[4].tag = 0xd7; sp[4].enc = ANKER_ENC_U8;  sp[4].type_byte = -1; sp[4].ival = ac_en;
    return anker_tlv_build_payload(sp, 5, buf, cap);
}

static void test_deadband_a1761_antidrift(void) {
    uint8_t last[64], cur[64], merged[64];
    int ln = build_a1761_sample(last, sizeof last, 100, 0, 80, 700, 1);
    expect(ln > 0, "a1761 base built");

    rec_t r;
    anker_emit em = { &r, er_str, er_i64, er_num, er_bool, er_obj, er_end, NULL };
    delta_test_ctx_t dc = { ANKER_MODEL_A1761, last, (size_t)ln, 1 };

    /* 100 W -> 101 W (|dw| = 1 < 2): suppressed. */
    int cn = build_a1761_sample(cur, sizeof cur, 101, 0, 80, 700, 1);
    memset(&r, 0, sizeof r);
    walk_t w = { cur, (size_t)cn, 0 };
    anker_decode_filtered(ANKER_MODEL_A1761, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 0, "a1761 1W delta suppressed");

    /* 100 -> 101 suppressed, while battery_pct 80 -> 81 MUST emit and merge preserves 100 W. */
    cn = build_a1761_sample(cur, sizeof cur, 101, 0, 81, 700, 1);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A1761, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 1 && rec_has(&r, "battery_pct"), "a1761 battery_pct never suppressed");

    size_t ml = anker_delta_merge(ANKER_MODEL_A1761, last, (size_t)ln, cur, (size_t)cn, merged, sizeof merged, 1);
    memcpy(last, merged, ml);
    ln = (int)ml;

    /* Next report 102 W against preserved 100 W (|102 - 100| = 2) -> emits! */
    cn = build_a1761_sample(cur, sizeof cur, 102, 0, 81, 700, 1);
    dc.prev = last; dc.prev_len = (size_t)ln;
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A1761, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 1 && rec_has(&r, "ac_output_power_w"), "a1761 2W drift emits");

    /* 0 -> 1 W on solar_input_power_w (0 <-> nonzero) emits immediately. */
    cn = build_a1761_sample(cur, sizeof cur, 100, 1, 81, 700, 1);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A1761, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 1 && rec_has(&r, "solar_input_power_w"), "a1761 0->1W emits immediately");

    /* Non-power setter/switch tags (ac_charge_power_w, ac_output_enabled) never suppressed. */
    cn = build_a1761_sample(cur, sizeof cur, 100, 0, 81, 701, 0);
    memset(&r, 0, sizeof r);
    w.body = cur; w.n = (size_t)cn; w.off = 0;
    anker_decode_filtered(ANKER_MODEL_A1761, next_host, &w, 0, keep_delta, &dc, &em, NULL);
    expect(r.nkeys == 2 && rec_has(&r, "ac_charge_power_w") && rec_has(&r, "ac_output_enabled"),
           "a1761 settings and switches never suppressed");
}

int main(void) {
    test_adv();
    test_country();
    test_keystream();
    test_setter_bytes();
    test_checks();
    test_decode();
    test_pinecil();
    test_decode_filtered();
    test_delta_unchanged_and_c1_only();
    test_deadband_a2687_antidrift();
    test_deadband_a1761_antidrift();
    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("ok\n");
    return 0;
}
