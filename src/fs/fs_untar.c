#include "fs/fs_untar.h"

#include <stdio.h>
#include <string.h>

enum {
    UNTAR_HDR = 0,
    UNTAR_DATA,
    UNTAR_PAD,
    UNTAR_SKIP_DATA,
    UNTAR_SKIP_PAD,
    UNTAR_DONE,
    UNTAR_ERR
};

void fs_untar_init(fs_untar_t *u,
                   fs_untar_begin_fn begin_cb,
                   fs_untar_write_fn write_cb,
                   fs_untar_end_fn end_cb,
                   void *ctx) {
    if (!u) { return; }
    memset(u, 0, sizeof(*u));
    u->state = UNTAR_HDR;
    u->begin_cb = begin_cb;
    u->write_cb = write_cb;
    u->end_cb = end_cb;
    u->ctx = ctx;
}

void fs_untar_set_err(fs_untar_t *u, const char *msg) {
    if (!u || !msg) { return; }
    snprintf(u->err, sizeof(u->err), "%s", msg);
}

static size_t bounded_len(const uint8_t *p, size_t cap) {
    size_t n = 0;
    while (n < cap && p[n] != 0) {
        n++;
    }
    return n;
}

static bool all_zero(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0) { return false; }
    }
    return true;
}

static bool all_blank_or_nul(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != 0 && p[i] != ' ') { return false; }
    }
    return true;
}

static bool parse_octal(const uint8_t *p, size_t n, uint64_t *out) {
    size_t i = 0;
    while (i < n && p[i] == ' ') {
        i++;
    }
    if (i == n || p[i] < '0' || p[i] > '7') {
        return false;
    }
    uint64_t v = 0;
    while (i < n && p[i] >= '0' && p[i] <= '7') {
        if (v > (UINT64_MAX >> 3)) {
            return false;
        }
        v = (v << 3) | (uint64_t)(p[i] - '0');
        i++;
    }
    while (i < n && (p[i] == ' ' || p[i] == '\0')) {
        i++;
    }
    if (i != n) {
        return false;
    }
    *out = v;
    return true;
}

static bool verify_checksum(const uint8_t hdr[512]) {
    uint64_t expected = 0;
    if (!parse_octal(hdr + 148, 8, &expected)) {
        return false;
    }
    uint32_t sum = 0;
    for (size_t i = 0; i < 512; i++) {
        sum += (i >= 148 && i < 156) ? (uint32_t)' ' : (uint32_t)hdr[i];
    }
    return expected == (uint64_t)sum;
}

static bool validate_path(const char *p, size_t len) {
    if (len == 0 || len > FS_UNTAR_PATH_MAX) {
        return false;
    }
    if (p[0] == '/') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)p[i];
        if (c < 0x20u || c == 0x7fu || c == '\\') {
            return false;
        }
    }
    const char *seg = p;
    for (;;) {
        const char *slash = strchr(seg, '/');
        size_t slen = slash ? (size_t)(slash - seg) : strlen(seg);
        if (slen == 0) {
            return false;
        }
        if ((slen == 1 && seg[0] == '.') ||
            (slen == 2 && seg[0] == '.' && seg[1] == '.')) {
            return false;
        }
        if (!slash) {
            return true;
        }
        seg = slash + 1;
    }
}

static int finish_file(fs_untar_t *u) {
    u->file_open = false;
    if (u->end_cb) {
        int rc = u->end_cb(u->ctx, u->path, true);
        if (rc < 0) {
            u->last_cb_err = rc;
            if (!u->err[0]) {
                fs_untar_set_err(u, "close failed");
            }
            return -1;
        }
    }
    u->files_written++;
    u->state = UNTAR_HDR;
    return 0;
}

static int parse_header(fs_untar_t *u) {
    if (all_zero(u->hdr, 512)) {
        u->zero_blocks++;
        if (u->zero_blocks >= 2) {
            u->state = UNTAR_DONE;
        }
        return 0;
    }
    u->zero_blocks = 0;

    if (!verify_checksum(u->hdr)) {
        fs_untar_set_err(u, "bad tar checksum");
        return -1;
    }

    uint8_t typeflag = u->hdr[156];
    bool is_file = (typeflag == '0' || typeflag == '\0');
    bool is_dir  = (typeflag == '5');
    bool is_pax  = (typeflag == 'x' || typeflag == 'g');

    if (!is_file && !is_dir && !is_pax) {
        fs_untar_set_err(u, "unsupported tar entry type");
        return -1;
    }

    uint64_t size = 0;
    if (is_dir && all_blank_or_nul(u->hdr + 124, 12)) {
        size = 0;
    } else if (!parse_octal(u->hdr + 124, 12, &size)) {
        fs_untar_set_err(u, "bad tar size");
        return -1;
    }
    if (size > FS_UNTAR_MAX_FILE_SIZE) {
        fs_untar_set_err(u, "file too large");
        return -1;
    }

    uint32_t data_len = (uint32_t)size;
    uint32_t pad_len = (uint32_t)((512u - (data_len % 512u)) % 512u);

    if (is_pax) {
        u->data_left = data_len;
        u->pad_left = pad_len;
        if (u->data_left > 0) {
            u->state = UNTAR_SKIP_DATA;
        } else if (u->pad_left > 0) {
            u->state = UNTAR_SKIP_PAD;
        } else {
            u->state = UNTAR_HDR;
        }
        return 0;
    }

    /* Assemble ustar prefix (345..499) + name (0..99). */
    char raw[260];
    size_t name_len = bounded_len(u->hdr, 100);
    size_t prefix_len = 0;
    if (memcmp(u->hdr + 257, "ustar\0", 6) == 0) {
        prefix_len = bounded_len(u->hdr + 345, 155);
    }
    size_t rlen = 0;
    if (prefix_len > 0) {
        memcpy(raw, u->hdr + 345, prefix_len);
        rlen = prefix_len;
        if (raw[rlen - 1] != '/' && (name_len == 0 || u->hdr[0] != '/')) {
            raw[rlen++] = '/';
        }
    }
    if (name_len > 0) {
        memcpy(raw + rlen, u->hdr, name_len);
        rlen += name_len;
    }
    raw[rlen] = '\0';

    if (raw[0] == '/') {
        fs_untar_set_err(u, "unsafe path");
        return -1;
    }

    const char *p = raw;
    while (p[0] == '.' && p[1] == '/') {
        p += 2;
    }

    if (is_dir) {
        size_t dlen = strlen(p);
        char dtmp[260];
        if (dlen >= sizeof(dtmp)) {
            fs_untar_set_err(u, "path too long");
            return -1;
        }
        memcpy(dtmp, p, dlen + 1);
        while (dlen > 0 && dtmp[dlen - 1] == '/') {
            dtmp[--dlen] = '\0';
        }
        if (dlen > 0 && !(dlen == 1 && dtmp[0] == '.')) {
            if (!validate_path(dtmp, dlen)) {
                fs_untar_set_err(u, "unsafe path");
                return -1;
            }
        }
        u->data_left = data_len;
        u->pad_left = pad_len;
        if (u->data_left > 0) {
            u->state = UNTAR_SKIP_DATA;
        } else if (u->pad_left > 0) {
            u->state = UNTAR_SKIP_PAD;
        } else {
            u->state = UNTAR_HDR;
        }
        return 0;
    }

    /* Regular file. */
    size_t plen = strlen(p);
    if (plen == 0) {
        fs_untar_set_err(u, "empty path");
        return -1;
    }
    if (plen > FS_UNTAR_PATH_MAX) {
        fs_untar_set_err(u, "path too long");
        return -1;
    }
    if (!validate_path(p, plen)) {
        fs_untar_set_err(u, "unsafe path");
        return -1;
    }

    memcpy(u->path, p, plen + 1);
    if (u->begin_cb) {
        int rc = u->begin_cb(u->ctx, u->path, data_len);
        if (rc < 0) {
            u->last_cb_err = rc;
            if (!u->err[0]) {
                fs_untar_set_err(u, "open failed");
            }
            return -1;
        }
    }
    u->file_open = true;
    u->data_left = data_len;
    u->pad_left = pad_len;
    if (u->data_left > 0) {
        u->state = UNTAR_DATA;
        return 0;
    }
    /* Zero-byte regular file: no data or padding blocks follow. */
    return finish_file(u);
}

int fs_untar_feed(fs_untar_t *u, const uint8_t *data, size_t len) {
    if (!u || u->state == UNTAR_ERR) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (!data) {
        fs_untar_set_err(u, "null data");
        fs_untar_abort(u);
        return -1;
    }

    while (len > 0) {
        switch (u->state) {
        case UNTAR_DONE:
            /* Ignore trailing zero padding past the 2-block EOF marker. */
            return 0;

        case UNTAR_HDR: {
            size_t need = 512u - u->hdr_len;
            size_t take = len < need ? len : need;
            memcpy(u->hdr + u->hdr_len, data, take);
            u->hdr_len = (uint16_t)(u->hdr_len + take);
            data += take;
            len -= take;
            if (u->hdr_len == 512u) {
                u->hdr_len = 0;
                if (parse_header(u) < 0) {
                    u->state = UNTAR_ERR;
                    return -1;
                }
            }
            break;
        }

        case UNTAR_DATA: {
            size_t take = len < u->data_left ? len : u->data_left;
            if (u->write_cb) {
                int rc = u->write_cb(u->ctx, data, take);
                if (rc < 0) {
                    u->last_cb_err = rc;
                    if (!u->err[0]) {
                        fs_untar_set_err(u, "write failed");
                    }
                    fs_untar_abort(u);
                    return -1;
                }
            }
            data += take;
            len -= take;
            u->data_left -= (uint32_t)take;
            u->bytes_written += (uint32_t)take;
            if (u->data_left == 0) {
                if (u->pad_left > 0) {
                    u->state = UNTAR_PAD;
                } else if (finish_file(u) < 0) {
                    u->state = UNTAR_ERR;
                    return -1;
                }
            }
            break;
        }

        case UNTAR_PAD: {
            size_t take = len < u->pad_left ? len : u->pad_left;
            data += take;
            len -= take;
            u->pad_left -= (uint32_t)take;
            if (u->pad_left == 0) {
                if (finish_file(u) < 0) {
                    u->state = UNTAR_ERR;
                    return -1;
                }
            }
            break;
        }

        case UNTAR_SKIP_DATA: {
            size_t take = len < u->data_left ? len : u->data_left;
            data += take;
            len -= take;
            u->data_left -= (uint32_t)take;
            if (u->data_left == 0) {
                u->state = u->pad_left > 0 ? UNTAR_SKIP_PAD : UNTAR_HDR;
            }
            break;
        }

        case UNTAR_SKIP_PAD: {
            size_t take = len < u->pad_left ? len : u->pad_left;
            data += take;
            len -= take;
            u->pad_left -= (uint32_t)take;
            if (u->pad_left == 0) {
                u->state = UNTAR_HDR;
            }
            break;
        }

        default:
            u->state = UNTAR_ERR;
            return -1;
        }
    }
    return 0;
}

int fs_untar_finish(fs_untar_t *u) {
    if (!u) { return -1; }
    if (u->state == UNTAR_DONE) {
        return 0;
    }
    if (u->state != UNTAR_ERR && !u->err[0]) {
        fs_untar_set_err(u, "truncated tar");
    }
    fs_untar_abort(u);
    return -1;
}

void fs_untar_abort(fs_untar_t *u) {
    if (!u) { return; }
    if (u->file_open) {
        u->file_open = false;
        if (u->end_cb) {
            (void)u->end_cb(u->ctx, u->path, false);
        }
    }
    if (u->state != UNTAR_DONE) {
        u->state = UNTAR_ERR;
    }
}
