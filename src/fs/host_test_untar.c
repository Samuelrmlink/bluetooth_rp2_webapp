#include "fs/fs_untar.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal ustar archive builder for tests ---------------------------- */

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} tar_buf_t;

static void tb_reserve(tar_buf_t *tb, size_t extra) {
    if (tb->len + extra <= tb->cap) { return; }
    size_t ncap = tb->cap ? tb->cap * 2 : 4096;
    while (ncap < tb->len + extra) { ncap *= 2; }
    tb->buf = (uint8_t *)realloc(tb->buf, ncap);
    assert(tb->buf != NULL);
    tb->cap = ncap;
}

static void tb_append(tar_buf_t *tb, const void *p, size_t n) {
    tb_reserve(tb, n);
    memcpy(tb->buf + tb->len, p, n);
    tb->len += n;
}

static void tb_append_zeros(tar_buf_t *tb, size_t n) {
    tb_reserve(tb, n);
    memset(tb->buf + tb->len, 0, n);
    tb->len += n;
}

static void write_octal(uint8_t *dst, size_t width, uint64_t val) {
    memset(dst, '0', width - 1);
    dst[width - 1] = '\0';
    for (size_t i = width - 1; i > 0; i--) {
        dst[i - 1] = (uint8_t)('0' + (val & 7u));
        val >>= 3;
    }
}

static void make_hdr(uint8_t h[512], const char *prefix, const char *name,
                     char typeflag, uint64_t size, bool bad_cksum) {
    memset(h, 0, 512);
    if (name) {
        size_t n = strlen(name);
        if (n > 100) { n = 100; }
        memcpy(h, name, n);
    }
    write_octal(h + 100, 8, typeflag == '5' ? 0755u : 0644u);
    write_octal(h + 108, 8, 0);
    write_octal(h + 116, 8, 0);
    write_octal(h + 124, 12, size);
    write_octal(h + 136, 12, 1700000000u);
    h[156] = (uint8_t)typeflag;
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    if (prefix && prefix[0]) {
        size_t pn = strlen(prefix);
        if (pn > 155) { pn = 155; }
        memcpy(h + 345, prefix, pn);
    }
    memset(h + 148, ' ', 8);
    uint32_t sum = 0;
    for (size_t i = 0; i < 512; i++) {
        sum += h[i];
    }
    if (bad_cksum) { sum += 1; }
    write_octal(h + 148, 7, sum);
    h[155] = ' ';
}

static void tb_add_entry(tar_buf_t *tb, const char *prefix, const char *name,
                         char typeflag, const void *data, size_t size) {
    uint8_t h[512];
    make_hdr(h, prefix, name, typeflag, size, false);
    tb_append(tb, h, 512);
    if (size > 0) {
        tb_append(tb, data, size);
        size_t pad = (512u - (size % 512u)) % 512u;
        if (pad) { tb_append_zeros(tb, pad); }
    }
}

static void tb_finish(tar_buf_t *tb, size_t extra_zero_blocks) {
    tb_append_zeros(tb, 1024u + extra_zero_blocks * 512u);
}

/* ---- Mock sink for verification ----------------------------------------- */

#define MAX_REC 16

typedef struct {
    char     path[132];
    uint8_t *data;
    size_t   len;
    size_t   cap;
    bool     closed_ok;
} rec_file_t;

typedef struct {
    rec_file_t files[MAX_REC];
    int        count;
    int        open_idx;
    int        abort_count;
    int        fail_write_after_bytes; /* -1 = disabled */
    int        written_total;
    bool       fail_begin;
    bool       fail_end;
} mock_ctx_t;

static void mock_reset(mock_ctx_t *m) {
    for (int i = 0; i < m->count; i++) {
        free(m->files[i].data);
    }
    memset(m, 0, sizeof(*m));
    m->open_idx = -1;
    m->fail_write_after_bytes = -1;
}

static int mock_begin(void *vctx, const char *path, uint32_t size) {
    mock_ctx_t *m = (mock_ctx_t *)vctx;
    assert(m->open_idx == -1);
    if (m->fail_begin) { return -1; }
    assert(m->count < MAX_REC);
    rec_file_t *f = &m->files[m->count];
    memset(f, 0, sizeof(*f));
    snprintf(f->path, sizeof(f->path), "%s", path);
    f->cap = size > 0 ? size : 1;
    f->data = (uint8_t *)malloc(f->cap);
    assert(f->data != NULL);
    m->open_idx = m->count++;
    return 0;
}

static int mock_write(void *vctx, const uint8_t *data, size_t len) {
    mock_ctx_t *m = (mock_ctx_t *)vctx;
    assert(m->open_idx >= 0);
    if (m->fail_write_after_bytes >= 0 &&
        m->written_total + (int)len > m->fail_write_after_bytes) {
        return -28;
    }
    rec_file_t *f = &m->files[m->open_idx];
    assert(f->len + len <= f->cap);
    memcpy(f->data + f->len, data, len);
    f->len += len;
    m->written_total += (int)len;
    return 0;
}

static int mock_end(void *vctx, const char *path, bool ok) {
    mock_ctx_t *m = (mock_ctx_t *)vctx;
    assert(m->open_idx >= 0);
    rec_file_t *f = &m->files[m->open_idx];
    assert(strcmp(f->path, path) == 0);
    m->open_idx = -1;
    if (!ok) {
        m->abort_count++;
        return 0;
    }
    if (m->fail_end) { return -1; }
    f->closed_ok = true;
    return 0;
}

static void feed_with_chunk(fs_untar_t *u, const uint8_t *buf, size_t len, size_t chunk) {
    size_t off = 0;
    while (off < len) {
        size_t n = (len - off) < chunk ? (len - off) : chunk;
        int rc = fs_untar_feed(u, buf + off, n);
        assert(rc == 0);
        off += n;
    }
    assert(fs_untar_finish(u) == 0);
}

/* ---- Tests -------------------------------------------------------------- */

static void test_multi_file_and_chunk_sizes(void) {
    tar_buf_t tb = {0};
    const char *f1 = "hello world\n";
    uint8_t f2[512];
    for (size_t i = 0; i < sizeof(f2); i++) { f2[i] = (uint8_t)(i & 0xffu); }
    uint8_t f3[1029];
    for (size_t i = 0; i < sizeof(f3); i++) { f3[i] = (uint8_t)((i * 7u + 3u) & 0xffu); }

    /* Root dir + subdir + leading ./ + zero-byte file + exact 512-byte file + padded file + PAX header + ustar prefix */
    tb_add_entry(&tb, NULL, "./", '5', NULL, 0);
    tb_add_entry(&tb, NULL, "./js/", '5', NULL, 0);
    tb_add_entry(&tb, NULL, "./js/pexui/", '5', NULL, 0);
    const char *pax = "20 mtime=1700000000\n";
    tb_add_entry(&tb, NULL, "pax_global_header", 'g', pax, strlen(pax));
    tb_add_entry(&tb, NULL, "PaxHeaders.0/index.js", 'x', pax, strlen(pax));
    tb_add_entry(&tb, NULL, "./js/pexui/index.js", '0', f1, strlen(f1));
    tb_add_entry(&tb, NULL, "empty.txt", '\0', NULL, 0);
    tb_add_entry(&tb, NULL, "exact512.bin", '0', f2, sizeof(f2));
    tb_add_entry(&tb, "a/very/deep/prefix/dir", "payload.dat", '0', f3, sizeof(f3));
    tb_finish(&tb, 4); /* extra trailing zero blocks */

    const size_t chunks[] = { 1, 2, 7, 13, 511, 512, 513, 1460, 4096, 65536 };
    for (size_t ci = 0; ci < sizeof(chunks) / sizeof(chunks[0]); ci++) {
        mock_ctx_t m = {0};
        m.open_idx = -1;
        m.fail_write_after_bytes = -1;
        fs_untar_t u;
        fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
        feed_with_chunk(&u, tb.buf, tb.len, chunks[ci]);

        assert(m.open_idx == -1);
        assert(m.abort_count == 0);
        assert(u.files_written == 4);
        assert(u.bytes_written == strlen(f1) + 0 + sizeof(f2) + sizeof(f3));
        assert(m.count == 4);

        assert(strcmp(m.files[0].path, "js/pexui/index.js") == 0);
        assert(m.files[0].closed_ok && m.files[0].len == strlen(f1));
        assert(memcmp(m.files[0].data, f1, strlen(f1)) == 0);

        assert(strcmp(m.files[1].path, "empty.txt") == 0);
        assert(m.files[1].closed_ok && m.files[1].len == 0);

        assert(strcmp(m.files[2].path, "exact512.bin") == 0);
        assert(m.files[2].closed_ok && m.files[2].len == sizeof(f2));
        assert(memcmp(m.files[2].data, f2, sizeof(f2)) == 0);

        assert(strcmp(m.files[3].path, "a/very/deep/prefix/dir/payload.dat") == 0);
        assert(m.files[3].closed_ok && m.files[3].len == sizeof(f3));
        assert(memcmp(m.files[3].data, f3, sizeof(f3)) == 0);

        mock_reset(&m);
    }
    free(tb.buf);
}

static void expect_path_rejected(const char *prefix, const char *name, char typeflag) {
    tar_buf_t tb = {0};
    tb_add_entry(&tb, prefix, name, typeflag, "abc", typeflag == '5' ? 0 : 3);
    tb_finish(&tb, 0);

    mock_ctx_t m = {0};
    m.open_idx = -1;
    m.fail_write_after_bytes = -1;
    fs_untar_t u;
    fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
    int rc = fs_untar_feed(&u, tb.buf, tb.len);
    assert(rc < 0);
    assert(u.err[0] != '\0');
    assert(m.count == 0);
    assert(m.open_idx == -1);
    mock_reset(&m);
    free(tb.buf);
}

static void test_unsafe_paths_and_headers(void) {
    expect_path_rejected(NULL, "../escape.js", '0');
    expect_path_rejected(NULL, "a/../b.js", '0');
    expect_path_rejected(NULL, "a/..", '0');
    expect_path_rejected(NULL, "/etc/passwd", '0');
    expect_path_rejected(NULL, ".//etc/passwd", '0');
    expect_path_rejected(NULL, "", '0');
    expect_path_rejected(NULL, "./", '0');
    expect_path_rejected(NULL, "a\\b.js", '0');
    expect_path_rejected(NULL, "bad\x01name", '0');
    expect_path_rejected(NULL, "a//b.js", '0');
    expect_path_rejected(NULL, "a/./b.js", '0');
    expect_path_rejected(NULL, "dir/", '0');
    expect_path_rejected("..", "file.js", '0');
    expect_path_rejected(NULL, "../evil/", '5');
    expect_path_rejected(NULL, "/absdir/", '5');
    /* Symlink rejected */
    expect_path_rejected(NULL, "link.js", '2');

    /* Bad checksum rejected */
    {
        uint8_t h[512];
        make_hdr(h, NULL, "ok.txt", '0', 0, true);
        mock_ctx_t m = {0};
        m.open_idx = -1;
        m.fail_write_after_bytes = -1;
        fs_untar_t u;
        fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
        assert(fs_untar_feed(&u, h, 512) < 0);
        assert(strstr(u.err, "checksum") != NULL);
        mock_reset(&m);
    }

    /* Size > 1 MiB rejected */
    {
        uint8_t h[512];
        make_hdr(h, NULL, "huge.bin", '0', FS_UNTAR_MAX_FILE_SIZE + 1, false);
        mock_ctx_t m = {0};
        m.open_idx = -1;
        m.fail_write_after_bytes = -1;
        fs_untar_t u;
        fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
        assert(fs_untar_feed(&u, h, 512) < 0);
        assert(strstr(u.err, "large") != NULL);
        mock_reset(&m);
    }
}

static void test_truncated_tar(void) {
    tar_buf_t tb = {0};
    const char *body = "some file data that is longer than ten bytes";
    tb_add_entry(&tb, NULL, "a.txt", '0', body, strlen(body));
    tb_finish(&tb, 0);

    /* Truncate in header, mid-data, mid-padding, missing second EOF block */
    const size_t cuts[] = { 100, 512 + 10, 512 + strlen(body) + 10, 512 + 512, 512 + 512 + 512 };
    for (size_t i = 0; i < sizeof(cuts) / sizeof(cuts[0]); i++) {
        mock_ctx_t m = {0};
        m.open_idx = -1;
        m.fail_write_after_bytes = -1;
        fs_untar_t u;
        fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
        assert(fs_untar_feed(&u, tb.buf, cuts[i]) == 0);
        assert(fs_untar_finish(&u) < 0);
        assert(m.open_idx == -1);
        /* Cuts mid-data and mid-padding must trigger abort callback */
        if (cuts[i] == 512 + 10 || cuts[i] == 512 + strlen(body) + 10) {
            assert(m.abort_count == 1);
            assert(!m.files[0].closed_ok);
        }
        /* Calling abort again is idempotent */
        fs_untar_abort(&u);
        if (cuts[i] == 512 + 10 || cuts[i] == 512 + strlen(body) + 10) {
            assert(m.abort_count == 1);
        }
        mock_reset(&m);
    }
    free(tb.buf);
}

static void test_write_error_abort(void) {
    tar_buf_t tb = {0};
    uint8_t data[2000];
    memset(data, 0x5a, sizeof(data));
    tb_add_entry(&tb, NULL, "big.bin", '0', data, sizeof(data));
    tb_finish(&tb, 0);

    mock_ctx_t m = {0};
    m.open_idx = -1;
    m.fail_write_after_bytes = 600;
    fs_untar_t u;
    fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
    int rc = fs_untar_feed(&u, tb.buf, tb.len);
    assert(rc < 0);
    assert(u.last_cb_err == -28);
    assert(m.open_idx == -1);
    assert(m.abort_count == 1);
    assert(!m.files[0].closed_ok);

    /* Subsequent feed returns -1 and does not double-abort */
    assert(fs_untar_feed(&u, tb.buf, 10) < 0);
    fs_untar_abort(&u);
    assert(m.abort_count == 1);

    mock_reset(&m);

    /* begin_cb error must not invoke end_cb */
    m.open_idx = -1;
    m.fail_write_after_bytes = -1;
    m.fail_begin = true;
    fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
    assert(fs_untar_feed(&u, tb.buf, tb.len) < 0);
    fs_untar_abort(&u);
    assert(m.abort_count == 0);
    mock_reset(&m);

    /* end_cb error propagates cleanly */
    m.open_idx = -1;
    m.fail_write_after_bytes = -1;
    m.fail_end = true;
    fs_untar_init(&u, mock_begin, mock_write, mock_end, &m);
    assert(fs_untar_feed(&u, tb.buf, tb.len) < 0);
    assert(m.abort_count == 0);
    mock_reset(&m);
    free(tb.buf);
}

int main(void) {
    test_multi_file_and_chunk_sizes();
    test_unsafe_paths_and_headers();
    test_truncated_tar();
    test_write_error_abort();
    printf("host_test_untar: all tests passed (sizeof(fs_untar_t)=%zu)\n", sizeof(fs_untar_t));
    return 0;
}
