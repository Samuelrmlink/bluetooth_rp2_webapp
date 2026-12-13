#include "pex.h"
#include "swd_tar.h"

#define TAR_BLK 512u

/* ---- async-safe pread helper (works identically for lfs:/ sync and sd:/ async) */
typedef struct {
    int        fd;
    uint32_t   off;
    uint8_t   *dst;
    uint32_t   want;
    uint32_t   done;
    swd_tar_cb cb;
    void      *arg;
    int        phase; /* 0 = seek, 1 = read */
} pread_ctx_t;

static pread_ctx_t s_pread;

static void pread_kick(void);

static void on_pread_fs(void *arg, int rc) {
    (void)arg;
    if (rc < 0) {
        swd_tar_cb cb = s_pread.cb;
        void *ca = s_pread.arg;
        s_pread.cb = NULL;
        if (cb) { cb(ca, rc); }
        return;
    }
    if (s_pread.phase == 0) {
        s_pread.phase = 1;
        pread_kick();
        return;
    }
    if (rc == 0) {
        swd_tar_cb cb = s_pread.cb;
        void *ca = s_pread.arg;
        int got = (int)s_pread.done;
        s_pread.cb = NULL;
        if (cb) { cb(ca, got); }
        return;
    }
    s_pread.done += (uint32_t)rc;
    if (s_pread.done >= s_pread.want) {
        swd_tar_cb cb = s_pread.cb;
        void *ca = s_pread.arg;
        int got = (int)s_pread.done;
        s_pread.cb = NULL;
        if (cb) { cb(ca, got); }
        return;
    }
    pread_kick();
}

static void pread_kick(void) {
    for (;;) {
        int rc;
        if (s_pread.phase == 0) {
            rc = pex_fs_seek(s_pread.fd, s_pread.off, on_pread_fs, NULL);
            if (rc == PEX_EPENDING) { return; }
            if (rc < 0) { on_pread_fs(NULL, rc); return; }
            s_pread.phase = 1;
        }
        rc = pex_fs_read(s_pread.fd, s_pread.dst + s_pread.done,
                         s_pread.want - s_pread.done, on_pread_fs, NULL);
        if (rc == PEX_EPENDING) { return; }
        if (rc <= 0 || s_pread.done + (uint32_t)rc >= s_pread.want) {
            on_pread_fs(NULL, rc);
            return;
        }
        s_pread.done += (uint32_t)rc;
    }
}

void swd_fs_pread(int fd, uint32_t off, void *dst, uint32_t n, swd_tar_cb cb, void *arg) {
    if (n == 0) {
        if (cb) { cb(arg, 0); }
        return;
    }
    s_pread.fd = fd;
    s_pread.off = off;
    s_pread.dst = (uint8_t *)dst;
    s_pread.want = n;
    s_pread.done = 0;
    s_pread.cb = cb;
    s_pread.arg = arg;
    s_pread.phase = 0;
    pread_kick();
}

#ifdef CONFIG_SWD_JOB_TAR

/* ---- ustar helpers -------------------------------------------------------- */
static uint32_t tar_oct(const uint8_t *p, int len) {
    uint32_t v = 0;
    int i = 0;
    while (i < len && (p[i] == ' ' || p[i] == '\0')) { i++; }
    while (i < len && p[i] >= '0' && p[i] <= '7') {
        v = (v << 3) | (uint32_t)(p[i] - '0');
        i++;
    }
    return v;
}

static int tar_is_zero(const uint8_t *h) {
    for (uint32_t i = 0; i < TAR_BLK; i++) {
        if (h[i] != 0) { return 0; }
    }
    return 1;
}

static int tar_checksum_ok(const uint8_t *h) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < TAR_BLK; i++) {
        sum += (i >= 148u && i < 156u) ? 32u : (uint32_t)h[i];
    }
    return sum == tar_oct(h + 148, 8);
}

static void tar_extract_name(const uint8_t *h, char *out, size_t cap) {
    char pfx[156], nm[101];
    size_t pl = 0, nl = 0;
    while (pl < 155 && h[345 + pl]) { pfx[pl] = (char)h[345 + pl]; pl++; }
    pfx[pl] = 0;
    while (nl < 100 && h[nl]) { nm[nl] = (char)h[nl]; nl++; }
    nm[nl] = 0;

    if (pl > 0 && strncmp((const char *)(h + 257), "ustar", 5) == 0) {
        pex_snprintf(out, cap, "%s/%s", pfx, nm);
    } else {
        pex_snprintf(out, cap, "%s", nm);
    }
    /* Normalize leading "./" */
    if (out[0] == '.' && out[1] == '/') {
        size_t l = strlen(out + 2);
        memmove(out, out + 2, l + 1);
    }
}

/* ---- tar indexing state machine ------------------------------------------- */
static struct {
    swd_tar_t *t;
    swd_tar_cb cb;
    void      *arg;
    uint8_t    hdr[TAR_BLK];
} s_idx;

static void idx_step(void *arg, int rc);

static void idx_next(void) {
    swd_tar_t *t = s_idx.t;
    if (t->scan_off + TAR_BLK > t->file_size) {
        swd_tar_cb cb = s_idx.cb;
        void *ca = s_idx.arg;
        s_idx.cb = NULL;
        if (cb) { cb(ca, PEX_OK); }
        return;
    }
    swd_fs_pread(t->fd, t->scan_off, s_idx.hdr, TAR_BLK, idx_step, NULL);
}

static void idx_step(void *arg, int rc) {
    (void)arg;
    swd_tar_t *t = s_idx.t;
    if (rc < 0 || rc < (int)TAR_BLK) {
        swd_tar_cb cb = s_idx.cb;
        void *ca = s_idx.arg;
        s_idx.cb = NULL;
        if (cb) { cb(ca, rc < 0 ? rc : PEX_EFORMAT); }
        return;
    }
    if (tar_is_zero(s_idx.hdr)) {
        swd_tar_cb cb = s_idx.cb;
        void *ca = s_idx.arg;
        s_idx.cb = NULL;
        if (cb) { cb(ca, PEX_OK); }
        return;
    }
    if (!tar_checksum_ok(s_idx.hdr)) {
        swd_tar_cb cb = s_idx.cb;
        void *ca = s_idx.arg;
        s_idx.cb = NULL;
        if (cb) { cb(ca, PEX_EFORMAT); }
        return;
    }

    uint8_t type = s_idx.hdr[156];
    uint32_t sz = tar_oct(s_idx.hdr + 124, 12);
    uint32_t data_off = t->scan_off + TAR_BLK;
    uint32_t padded = (sz + TAR_BLK - 1u) & ~(TAR_BLK - 1u);
    if (data_off + sz > t->file_size) {
        swd_tar_cb cb = s_idx.cb;
        void *ca = s_idx.arg;
        s_idx.cb = NULL;
        if (cb) { cb(ca, PEX_EFORMAT); }
        return;
    }

    if ((type == '0' || type == '\0') && t->n_entries < SWD_TAR_MAX_ENTRIES) {
        swd_tar_entry_t *e = &t->entries[t->n_entries];
        tar_extract_name(s_idx.hdr, e->name, sizeof e->name);
        if (e->name[0] && e->name[strlen(e->name) - 1] != '/') {
            e->data_off = data_off;
            e->size = sz;
            t->n_entries++;
        }
    }
    t->scan_off = data_off + padded;
    idx_next();
}

void swd_tar_init(swd_tar_t *t) {
    memset(t, 0, sizeof *t);
    t->fd = -1;
}

void swd_tar_close(swd_tar_t *t) {
    if (t && t->fd >= 0) {
        pex_fs_close(t->fd);
        t->fd = -1;
    }
}

void swd_tar_index_start(swd_tar_t *t, int fd, uint32_t file_size, swd_tar_cb cb, void *arg) {
    swd_tar_init(t);
    t->fd = fd;
    t->file_size = file_size;
    s_idx.t = t;
    s_idx.cb = cb;
    s_idx.arg = arg;
    idx_next();
}

const swd_tar_entry_t *swd_tar_find(const swd_tar_t *t, const char *name) {
    if (!t || !name) { return NULL; }
    if (name[0] == '.' && name[1] == '/') { name += 2; }
    for (int i = 0; i < t->n_entries; i++) {
        if (strcmp(t->entries[i].name, name) == 0) { return &t->entries[i]; }
    }
    return NULL;
}

/* ---- O(1)-RAM streaming step reader inside manifest.json ------------------ */
static struct {
    swd_tar_t *t;
    swd_tar_cb cb;
    void      *arg;
    char      *out;
    size_t     cap;
    uint32_t   pos;
    uint8_t    win[256];
    int        mode; /* 0 = find "steps":[, 1 = next object '{'...'}' */
    int        in_str;
    int        esc;
    int        depth;
    size_t     out_len;
    int        state; /* 0 = seek key, 1 = seek ':', 2 = seek '[' */
    uint8_t    match;
} s_mscan;

static void mscan_chunk(void *arg, int rc);

static void mscan_read_more(void) {
    swd_tar_t *t = s_mscan.t;
    uint32_t end = t->manifest_off + t->manifest_size;
    if (s_mscan.pos >= end) {
        swd_tar_cb cb = s_mscan.cb;
        void *ca = s_mscan.arg;
        s_mscan.cb = NULL;
        if (s_mscan.mode == 0) {
            if (cb) { cb(ca, PEX_ENOENT); }
        } else {
            t->steps_done = 1;
            if (cb) { cb(ca, 0); }
        }
        return;
    }
    uint32_t n = end - s_mscan.pos;
    if (n > sizeof s_mscan.win) { n = sizeof s_mscan.win; }
    swd_fs_pread(t->fd, s_mscan.pos, s_mscan.win, n, mscan_chunk, NULL);
}

static void mscan_chunk(void *arg, int rc) {
    (void)arg;
    swd_tar_t *t = s_mscan.t;
    if (rc <= 0) {
        swd_tar_cb cb = s_mscan.cb;
        void *ca = s_mscan.arg;
        s_mscan.cb = NULL;
        if (cb) { cb(ca, rc < 0 ? rc : PEX_EFORMAT); }
        return;
    }

    if (s_mscan.mode == 0) {
        static const char key[] = "\"steps\"";
        for (int i = 0; i < rc; i++) {
            uint8_t c = s_mscan.win[i];
            if (s_mscan.state == 0) {
                if (s_mscan.esc) { s_mscan.esc = 0; continue; }
                if (s_mscan.in_str) {
                    if (c == '\\') { s_mscan.esc = 1; continue; }
                    if (c == '"') { s_mscan.in_str = 0; }
                } else if (c == '"') {
                    s_mscan.in_str = 1;
                }
                if (c == (uint8_t)key[s_mscan.match]) {
                    s_mscan.match++;
                    if (s_mscan.match == sizeof(key) - 1u) {
                        s_mscan.state = 1;
                        s_mscan.in_str = 0;
                        s_mscan.match = 0;
                    }
                } else {
                    s_mscan.match = (c == '"') ? 1u : 0u;
                }
            } else if (s_mscan.state == 1) {
                if (c == ':') { s_mscan.state = 2; }
                else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') { s_mscan.state = 0; }
            } else if (s_mscan.state == 2) {
                if (c == '[') {
                    t->steps_cur_off = s_mscan.pos + (uint32_t)i + 1u;
                    t->steps_end_off = t->manifest_off + t->manifest_size;
                    swd_tar_cb cb = s_mscan.cb;
                    void *ca = s_mscan.arg;
                    s_mscan.cb = NULL;
                    if (cb) { cb(ca, PEX_OK); }
                    return;
                }
                if (c != ' ' && c != '\t' && c != '\r' && c != '\n') { s_mscan.state = 0; }
            }
        }
        s_mscan.pos += (uint32_t)rc;
        mscan_read_more();
        return;
    }

    /* mode == 1: extract next '{ ... }' element inside steps array */
    for (int i = 0; i < rc; i++) {
        char c = (char)s_mscan.win[i];
        if (s_mscan.depth == 0) {
            if (c == ']') {
                t->steps_cur_off = s_mscan.pos + (uint32_t)i + 1u;
                t->steps_done = 1;
                swd_tar_cb cb = s_mscan.cb;
                void *ca = s_mscan.arg;
                s_mscan.cb = NULL;
                if (cb) { cb(ca, 0); }
                return;
            }
            if (c == '{') {
                s_mscan.depth = 1;
                s_mscan.in_str = 0;
                s_mscan.esc = 0;
                s_mscan.out_len = 0;
                if (s_mscan.out_len + 1 < s_mscan.cap) { s_mscan.out[s_mscan.out_len++] = c; }
            }
            continue;
        }
        if (s_mscan.out_len + 1 >= s_mscan.cap) {
            swd_tar_cb cb = s_mscan.cb;
            void *ca = s_mscan.arg;
            s_mscan.cb = NULL;
            if (cb) { cb(ca, PEX_ENOSPC); }
            return;
        }
        s_mscan.out[s_mscan.out_len++] = c;
        if (s_mscan.esc) { s_mscan.esc = 0; continue; }
        if (s_mscan.in_str) {
            if (c == '\\') { s_mscan.esc = 1; }
            else if (c == '"') { s_mscan.in_str = 0; }
            continue;
        }
        if (c == '"') { s_mscan.in_str = 1; }
        else if (c == '{') { s_mscan.depth++; }
        else if (c == '}') {
            s_mscan.depth--;
            if (s_mscan.depth == 0) {
                s_mscan.out[s_mscan.out_len] = 0;
                t->steps_cur_off = s_mscan.pos + (uint32_t)i + 1u;
                int len = (int)s_mscan.out_len;
                swd_tar_cb cb = s_mscan.cb;
                void *ca = s_mscan.arg;
                s_mscan.cb = NULL;
                if (cb) { cb(ca, len); }
                return;
            }
        }
    }
    s_mscan.pos += (uint32_t)rc;
    mscan_read_more();
}

void swd_tar_steps_begin(swd_tar_t *t, const swd_tar_entry_t *manifest, swd_tar_cb cb, void *arg) {
    if (!t || !manifest) {
        if (cb) { cb(arg, PEX_EINVAL); }
        return;
    }
    t->manifest_off = manifest->data_off;
    t->manifest_size = manifest->size;
    t->steps_done = 0;
    memset(&s_mscan, 0, sizeof s_mscan);
    s_mscan.t = t;
    s_mscan.cb = cb;
    s_mscan.arg = arg;
    s_mscan.pos = manifest->data_off;
    s_mscan.mode = 0;
    mscan_read_more();
}

void swd_tar_next_step(swd_tar_t *t, char *out_buf, size_t cap, swd_tar_cb cb, void *arg) {
    if (!t || !out_buf || cap < 4) {
        if (cb) { cb(arg, PEX_EINVAL); }
        return;
    }
    if (t->steps_done) {
        if (cb) { cb(arg, 0); }
        return;
    }
    memset(&s_mscan, 0, sizeof s_mscan);
    s_mscan.t = t;
    s_mscan.cb = cb;
    s_mscan.arg = arg;
    s_mscan.out = out_buf;
    s_mscan.cap = cap;
    s_mscan.pos = t->steps_cur_off;
    s_mscan.mode = 1;
    mscan_read_more();
}

#endif
