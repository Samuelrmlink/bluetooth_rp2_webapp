#include "smp_cbor.h"
#include <string.h>

void smp_hdr_encode(uint8_t out[SMP_HDR_LEN], const smp_hdr_t *h) {
    out[0] = h->op;
    out[1] = h->flags;
    out[2] = (uint8_t)(h->len >> 8);
    out[3] = (uint8_t)(h->len & 0xFFu);
    out[4] = (uint8_t)(h->group >> 8);
    out[5] = (uint8_t)(h->group & 0xFFu);
    out[6] = h->seq;
    out[7] = h->id;
}

int smp_hdr_decode(const uint8_t *in, size_t n, smp_hdr_t *h) {
    if (!in || !h || n < SMP_HDR_LEN) { return -1; }
    h->op    = in[0];
    h->flags = in[1];
    h->len   = (uint16_t)(((uint16_t)in[2] << 8) | in[3]);
    h->group = (uint16_t)(((uint16_t)in[4] << 8) | in[5]);
    h->seq   = in[6];
    h->id    = in[7];
    return 0;
}

/* ---- CBOR encoder --------------------------------------------------------- */
void smp_cw_init(smp_cw_t *w, uint8_t *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->err = 0;
}

static void put_u8(smp_cw_t *w, uint8_t b) {
    if (w->err || w->len >= w->cap) { w->err = 1; return; }
    w->buf[w->len++] = b;
}

static void put_head(smp_cw_t *w, uint8_t major, uint64_t val) {
    uint8_t m = (uint8_t)(major << 5);
    if (val < 24u) {
        put_u8(w, (uint8_t)(m | val));
    } else if (val <= 0xFFu) {
        put_u8(w, (uint8_t)(m | 24u));
        put_u8(w, (uint8_t)val);
    } else if (val <= 0xFFFFu) {
        put_u8(w, (uint8_t)(m | 25u));
        put_u8(w, (uint8_t)(val >> 8));
        put_u8(w, (uint8_t)(val & 0xFFu));
    } else if (val <= 0xFFFFFFFFu) {
        put_u8(w, (uint8_t)(m | 26u));
        put_u8(w, (uint8_t)(val >> 24));
        put_u8(w, (uint8_t)(val >> 16));
        put_u8(w, (uint8_t)(val >> 8));
        put_u8(w, (uint8_t)(val & 0xFFu));
    } else {
        put_u8(w, (uint8_t)(m | 27u));
        for (int i = 7; i >= 0; i--) {
            put_u8(w, (uint8_t)((val >> (i * 8)) & 0xFFu));
        }
    }
}

void smp_cw_map(smp_cw_t *w, uint32_t pairs) { put_head(w, 5u, pairs); }
void smp_cw_uint(smp_cw_t *w, uint64_t v)    { put_head(w, 0u, v); }
void smp_cw_bool(smp_cw_t *w, int b)         { put_u8(w, b ? 0xF5u : 0xF4u); }

void smp_cw_tstr(smp_cw_t *w, const char *s) {
    size_t n = strlen(s);
    put_head(w, 3u, n);
    if (w->err || w->len + n > w->cap) { w->err = 1; return; }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
}

void smp_cw_bstr(smp_cw_t *w, const uint8_t *p, size_t n) {
    put_head(w, 2u, n);
    if (w->err || w->len + n > w->cap) { w->err = 1; return; }
    if (n > 0u) { memcpy(w->buf + w->len, p, n); }
    w->len += n;
}

/* ---- CBOR decoder --------------------------------------------------------- */
typedef struct {
    const uint8_t *p;
    size_t         len;
    size_t         pos;
} cr_t;

static int cr_u8(cr_t *r, uint8_t *out) {
    if (r->pos >= r->len) { return -1; }
    *out = r->p[r->pos++];
    return 0;
}

static int cr_head(cr_t *r, uint8_t *major, uint64_t *val, int *indef) {
    uint8_t b = 0;
    if (cr_u8(r, &b) < 0) { return -1; }
    *major = (uint8_t)(b >> 5);
    uint8_t ai = (uint8_t)(b & 0x1Fu);
    *indef = 0;
    if (ai < 24u) { *val = ai; return 0; }
    if (ai == 24u) {
        uint8_t v = 0;
        if (cr_u8(r, &v) < 0) { return -1; }
        *val = v; return 0;
    }
    if (ai == 25u) {
        if (r->pos + 2u > r->len) { return -1; }
        *val = ((uint64_t)r->p[r->pos] << 8) | r->p[r->pos + 1u];
        r->pos += 2u; return 0;
    }
    if (ai == 26u) {
        if (r->pos + 4u > r->len) { return -1; }
        *val = ((uint64_t)r->p[r->pos] << 24) | ((uint64_t)r->p[r->pos + 1u] << 16) |
               ((uint64_t)r->p[r->pos + 2u] << 8) | r->p[r->pos + 3u];
        r->pos += 4u; return 0;
    }
    if (ai == 27u) {
        if (r->pos + 8u > r->len) { return -1; }
        uint64_t v = 0;
        for (int i = 0; i < 8; i++) { v = (v << 8) | r->p[r->pos + (size_t)i]; }
        r->pos += 8u; *val = v; return 0;
    }
    if (ai == 31u) { *indef = 1; *val = 0; return 0; }
    return -1;
}

static int cr_skip(cr_t *r, int depth);

static int cr_skip(cr_t *r, int depth) {
    if (depth > 8) { return -1; }
    uint8_t maj = 0;
    uint64_t val = 0;
    int indef = 0;
    if (cr_head(r, &maj, &val, &indef) < 0) { return -1; }
    if (maj == 0u || maj == 1u) { return 0; }
    if (maj == 2u || maj == 3u) {
        if (indef) {
            while (r->pos < r->len && r->p[r->pos] != 0xFFu) {
                if (cr_skip(r, depth + 1) < 0) { return -1; }
            }
            if (r->pos >= r->len) { return -1; }
            r->pos++;
            return 0;
        }
        if (val > r->len - r->pos) { return -1; }
        r->pos += (size_t)val;
        return 0;
    }
    if (maj == 4u) {
        if (indef) {
            while (r->pos < r->len && r->p[r->pos] != 0xFFu) {
                if (cr_skip(r, depth + 1) < 0) { return -1; }
            }
            if (r->pos >= r->len) { return -1; }
            r->pos++;
            return 0;
        }
        for (uint64_t i = 0; i < val; i++) {
            if (cr_skip(r, depth + 1) < 0) { return -1; }
        }
        return 0;
    }
    if (maj == 5u) {
        if (indef) {
            while (r->pos < r->len && r->p[r->pos] != 0xFFu) {
                if (cr_skip(r, depth + 1) < 0 || cr_skip(r, depth + 1) < 0) { return -1; }
            }
            if (r->pos >= r->len) { return -1; }
            r->pos++;
            return 0;
        }
        for (uint64_t i = 0; i < val; i++) {
            if (cr_skip(r, depth + 1) < 0 || cr_skip(r, depth + 1) < 0) { return -1; }
        }
        return 0;
    }
    if (maj == 6u) { return cr_skip(r, depth + 1); }
    if (maj == 7u) { return 0; }
    return -1;
}

static int cr_read_str(cr_t *r, char *out, size_t cap) {
    uint8_t maj = 0; uint64_t val = 0; int indef = 0;
    if (cr_head(r, &maj, &val, &indef) < 0 || maj != 3u || indef) { return -1; }
    if (val > r->len - r->pos) { return -1; }
    size_t copy = (size_t)val;
    if (copy >= cap) { copy = cap - 1u; }
    if (copy > 0u) { memcpy(out, r->p + r->pos, copy); }
    out[copy] = 0;
    r->pos += (size_t)val;
    return 0;
}

static int cr_read_int(cr_t *r, int64_t *out) {
    uint8_t maj = 0; uint64_t val = 0; int indef = 0;
    if (cr_head(r, &maj, &val, &indef) < 0 || indef) { return -1; }
    if (maj == 0u) { *out = (int64_t)val; return 0; }
    if (maj == 1u) { *out = -1 - (int64_t)val; return 0; }
    return -1;
}

static int cr_read_bool(cr_t *r, int *out) {
    uint8_t b = 0;
    if (cr_u8(r, &b) < 0) { return -1; }
    if (b == 0xF4u) { *out = 0; return 0; }
    if (b == 0xF5u) { *out = 1; return 0; }
    return -1;
}

static int parse_slot_map(cr_t *r, smp_slot_t *sl) {
    uint8_t maj = 0; uint64_t count = 0; int indef = 0;
    if (cr_head(r, &maj, &count, &indef) < 0 || maj != 5u) { return -1; }
    memset(sl, 0, sizeof *sl);
    uint64_t i = 0;
    while (indef ? (r->pos < r->len && r->p[r->pos] != 0xFFu) : (i < count)) {
        char key[24];
        if (cr_read_str(r, key, sizeof key) < 0) { return -1; }
        int64_t iv = 0;
        int bv = 0;
        if (strcmp(key, "image") == 0) {
            if (cr_read_int(r, &iv) < 0) { return -1; }
            sl->image = (uint32_t)iv;
        } else if (strcmp(key, "slot") == 0) {
            if (cr_read_int(r, &iv) < 0) { return -1; }
            sl->slot = (uint32_t)iv;
        } else if (strcmp(key, "version") == 0) {
            if (cr_read_str(r, sl->version, sizeof sl->version) < 0) { return -1; }
        } else if (strcmp(key, "hash") == 0) {
            uint8_t bm = 0; uint64_t bl = 0; int bi = 0;
            if (cr_head(r, &bm, &bl, &bi) < 0 || bm != 2u || bi || bl > r->len - r->pos) { return -1; }
            if (bl == 32u) {
                memcpy(sl->hash, r->p + r->pos, 32u);
                sl->has_hash = 1u;
            }
            r->pos += (size_t)bl;
        } else if (strcmp(key, "bootable") == 0) {
            if (cr_read_bool(r, &bv) < 0) { return -1; }
            sl->bootable = (uint8_t)bv;
        } else if (strcmp(key, "pending") == 0) {
            if (cr_read_bool(r, &bv) < 0) { return -1; }
            sl->pending = (uint8_t)bv;
        } else if (strcmp(key, "confirmed") == 0) {
            if (cr_read_bool(r, &bv) < 0) { return -1; }
            sl->confirmed = (uint8_t)bv;
        } else if (strcmp(key, "active") == 0) {
            if (cr_read_bool(r, &bv) < 0) { return -1; }
            sl->active = (uint8_t)bv;
        } else if (strcmp(key, "permanent") == 0) {
            if (cr_read_bool(r, &bv) < 0) { return -1; }
            sl->permanent = (uint8_t)bv;
        } else {
            if (cr_skip(r, 0) < 0) { return -1; }
        }
        i++;
    }
    if (indef) {
        if (r->pos >= r->len || r->p[r->pos] != 0xFFu) { return -1; }
        r->pos++;
    }
    return 0;
}

static int parse_err_map(cr_t *r, smp_rsp_t *out) {
    uint8_t maj = 0; uint64_t count = 0; int indef = 0;
    if (cr_head(r, &maj, &count, &indef) < 0 || maj != 5u) { return -1; }
    out->has_err = 1;
    uint64_t i = 0;
    while (indef ? (r->pos < r->len && r->p[r->pos] != 0xFFu) : (i < count)) {
        char key[16];
        if (cr_read_str(r, key, sizeof key) < 0) { return -1; }
        int64_t iv = 0;
        if (strcmp(key, "group") == 0) {
            if (cr_read_int(r, &iv) < 0) { return -1; }
            out->err_group = (uint32_t)iv;
        } else if (strcmp(key, "rc") == 0) {
            if (cr_read_int(r, &iv) < 0) { return -1; }
            out->err_rc = (int32_t)iv;
        } else {
            if (cr_skip(r, 0) < 0) { return -1; }
        }
        i++;
    }
    if (indef) {
        if (r->pos >= r->len || r->p[r->pos] != 0xFFu) { return -1; }
        r->pos++;
    }
    return 0;
}

int smp_cbor_parse_rsp(const uint8_t *data, size_t len, smp_rsp_t *out) {
    if (!out) { return -1; }
    memset(out, 0, sizeof *out);
    if (!data || len == 0u) { return 0; }

    cr_t r = { data, len, 0 };
    uint8_t maj = 0; uint64_t count = 0; int indef = 0;
    if (cr_head(&r, &maj, &count, &indef) < 0 || maj != 5u) { return -1; }

    uint64_t i = 0;
    while (indef ? (r.pos < r.len && r.p[r.pos] != 0xFFu) : (i < count)) {
        char key[24];
        if (cr_read_str(&r, key, sizeof key) < 0) { return -1; }
        int64_t iv = 0;
        if (strcmp(key, "rc") == 0) {
            if (cr_read_int(&r, &iv) < 0) { return -1; }
            out->has_rc = 1;
            out->rc = (int32_t)iv;
        } else if (strcmp(key, "off") == 0) {
            if (cr_read_int(&r, &iv) < 0) { return -1; }
            out->has_off = 1;
            out->off = (uint32_t)iv;
        } else if (strcmp(key, "r") == 0) {
            if (cr_read_str(&r, out->echo, sizeof out->echo) < 0) { return -1; }
            out->has_echo = 1;
        } else if (strcmp(key, "buf_size") == 0) {
            if (cr_read_int(&r, &iv) < 0) { return -1; }
            out->has_params = 1;
            out->buf_size = (uint32_t)iv;
        } else if (strcmp(key, "buf_count") == 0) {
            if (cr_read_int(&r, &iv) < 0) { return -1; }
            out->has_params = 1;
            out->buf_count = (uint32_t)iv;
        } else if (strcmp(key, "err") == 0) {
            if (parse_err_map(&r, out) < 0) { return -1; }
        } else if (strcmp(key, "images") == 0) {
            uint8_t am = 0; uint64_t ac = 0; int ai = 0;
            if (cr_head(&r, &am, &ac, &ai) < 0 || am != 4u) { return -1; }
            uint64_t j = 0;
            while (ai ? (r.pos < r.len && r.p[r.pos] != 0xFFu) : (j < ac)) {
                if (out->n_slots < SMP_MAX_SLOTS) {
                    if (parse_slot_map(&r, &out->slots[out->n_slots]) < 0) { return -1; }
                    out->n_slots++;
                } else {
                    if (cr_skip(&r, 0) < 0) { return -1; }
                }
                j++;
            }
            if (ai) {
                if (r.pos >= r.len || r.p[r.pos] != 0xFFu) { return -1; }
                r.pos++;
            }
        } else {
            if (cr_skip(&r, 0) < 0) { return -1; }
        }
        i++;
    }
    if (indef) {
        if (r.pos >= r.len || r.p[r.pos] != 0xFFu) { return -1; }
        r.pos++;
    }
    return 0;
}
