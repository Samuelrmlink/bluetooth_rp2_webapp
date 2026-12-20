/*
 * MCUmgr fs group (8) over LittleFS on ESP32-C5 / ESP32-C6.
 *
 * Implements standard MCUmgr file management commands (download, upload,
 * status, sha256/crc32 hash, supported, close) plus directory list (ID 5),
 * delete (ID 6), mkdir (ID 7), and rename (ID 8).
 *
 * Delta uploads: if an uploaded file begins with the "BTGD" magic, the server
 * verifies base_sha256 against the existing file at `name`, reconstructs the
 * patched file into a temporary sibling file, verifies SHA-256(output) ==
 * new_sha256, and atomically swaps it over `name` via fs_replace(). On any
 * mismatch or transport drop, the temporary file is removed and the original
 * file remains untouched.
 */
#include "ota/smp.h"
#include "ota/delta.h"
#include "ota/crc32.h"
#include "crypto/sha256.h"
#include "fs_lfs.h"
#include "pex_esp_groups.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

enum {
    FS_ERR_INVALID_NAME = 2, FS_ERR_NOT_FOUND = 3, FS_ERR_IS_DIRECTORY = 4, FS_ERR_OPEN_FAILED = 5,
    FS_ERR_SEEK_FAILED = 6, FS_ERR_READ_FAILED = 7, FS_ERR_TRUNCATE_FAILED = 8, FS_ERR_DELETE_FAILED = 9,
    FS_ERR_WRITE_FAILED = 10, FS_ERR_OFFSET_NOT_VALID = 11, FS_ERR_OFFSET_LARGER_THAN_FILE = 12,
    FS_ERR_CHECKSUM_HASH_NOT_FOUND = 13, FS_ERR_MOUNT_POINT_NOT_FOUND = 14,
    FS_ERR_READ_ONLY_FILESYSTEM = 15, FS_ERR_FILE_EMPTY = 16,
};

#define FS_PATH_MAX      128u
#define FS_FILE_MAX      (1024u * 1024u)
#define FS_IDLE_CLOSE_MS 10000u
#define DL_CHUNK         1024u

static const char *TAG = "smp_fs";

static struct {
    bool active;
    bool decided;
    bool is_delta;
    char name[FS_PATH_MAX + 1];
    char tmp_name[FS_PATH_MAX + 1];
    uint8_t peek[4];
    size_t peek_fill;
    uint32_t expected;
    uint32_t off;
    uint32_t last_ms;
    fs_wr_t *w;
    fs_rd_t *base_rd;
    delta_dec_t dec;
} wr;

static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool valid_rel_path(const char *p) {
    if (!p || !p[0] || p[0] == '/' || strlen(p) > FS_PATH_MAX) return false;
    if (strstr(p, "..")) return false;
    for (const char *s = p; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == '\\') return false;
    }
    return true;
}

static bool map_path_key(const smp_req_t *req, const char *key, char *out, size_t cap, bool allow_root) {
    char raw[FS_PATH_MAX + 16];
    if (!cbor_get_tstr(req->payload, req->plen, key, raw, sizeof raw)) {
        if (allow_root) { out[0] = 0; return true; }
        return false;
    }
    const char *p = raw;
    while (*p == '/') p++;
    if (strncmp(p, "lfs/", 4) == 0) p += 4;
    else if (strcmp(p, "lfs") == 0) p += 3;
    while (*p == '/') p++;
    size_t n = strlen(p);
    while (n > 0 && p[n - 1] == '/') n--;
    if (n == 0) {
        if (allow_root) { out[0] = 0; return true; }
        return false;
    }
    if (n >= cap) return false;
    memcpy(out, p, n);
    out[n] = 0;
    return valid_rel_path(out);
}

static bool map_name(const smp_req_t *req, char *out, size_t cap, bool allow_root) {
    return map_path_key(req, "name", out, cap, allow_root);
}

static void abort_write(void) {
    if (!wr.active) return;
    if (wr.w) { fs_close_write(wr.w, true); wr.w = NULL; }
    if (wr.base_rd) { fs_close_read(wr.base_rd); wr.base_rd = NULL; }
    if (wr.is_delta) {
        if (wr.tmp_name[0]) fs_delete(wr.tmp_name);
    } else if (wr.decided) {
        fs_delete(wr.name);
    }
    wr.active = false;
}

static int fs_delta_on_hdr(void *ctx, const btgd_hdr_t *hdr) {
    (void)ctx;
    if (hdr->new_len > FS_FILE_MAX) return DELTA_ERR_SIZE;
    if (hdr->base_len > 0) {
        uint32_t bsize = 0;
        wr.base_rd = fs_open_read(wr.name, &bsize);
        if (!wr.base_rd || bsize != hdr->base_len) return DELTA_ERR_BASE;
        sha256_ctx_t sc;
        sha256_init(&sc);
        uint8_t buf[512];
        uint32_t off = 0;
        while (off < bsize) {
            uint32_t chunk = (bsize - off > sizeof buf) ? sizeof buf : (bsize - off);
            if (fs_pread(wr.base_rd, off, buf, chunk) != (int)chunk) return DELTA_ERR_IO;
            sha256_update(&sc, buf, chunk);
            off += chunk;
        }
        uint8_t digest[32];
        sha256_final(&sc, digest);
        if (memcmp(digest, hdr->base_sha256, 32) != 0) {
            ESP_LOGW(TAG, "delta base mismatch for %s", wr.name);
            return DELTA_ERR_BASE;
        }
    }
    wr.w = fs_open_write(wr.tmp_name);
    if (!wr.w) return DELTA_ERR_IO;
    return DELTA_OK;
}

static int fs_delta_read_base(void *ctx, uint32_t off, uint8_t *dst, size_t n) {
    (void)ctx;
    if (!wr.base_rd) return -1;
    return fs_pread(wr.base_rd, off, dst, (uint32_t)n) == (int)n ? 0 : -1;
}

static int fs_delta_write_out(void *ctx, const uint8_t *src, size_t n) {
    (void)ctx;
    if (!wr.w) return -1;
    return fs_pwrite(wr.w, src, (uint32_t)n) == 0 ? 0 : -1;
}

static int map_fs_delta_err(int rc) {
    if (rc == DELTA_ERR_BASE || rc == DELTA_ERR_HASH || rc == DELTA_ERR_CORRUPT || rc == DELTA_ERR_BOUNDS)
        return MGMT_ERR_ECORRUPT;
    return SMP_GERR(FS_ERR_WRITE_FAILED);
}

static int h_download(const smp_req_t *req, cbor_enc_t *e) {
    char name[FS_PATH_MAX + 1];
    if (!map_name(req, name, sizeof name, false)) return SMP_GERR(FS_ERR_INVALID_NAME);
    uint64_t off = 0, lim = 0;
    cbor_get_uint(req->payload, req->plen, "off", &off);
    cbor_get_uint(req->payload, req->plen, "max", &lim);
    if (fs_is_dir(name)) return SMP_GERR(FS_ERR_IS_DIRECTORY);
    uint32_t size = 0;
    fs_rd_t *r = fs_open_read(name, &size);
    if (!r) return SMP_GERR(FS_ERR_NOT_FOUND);
    if (off > size) { fs_close_read(r); return SMP_GERR(FS_ERR_OFFSET_LARGER_THAN_FILE); }
    static uint8_t buf[DL_CHUNK];
    uint32_t rem = size - (uint32_t)off;
    uint32_t want = rem > sizeof buf ? sizeof buf : rem;
    if (lim > 0 && lim < want) want = (uint32_t)lim;
    int got = 0;
    if (want > 0) {
        got = fs_pread(r, (uint32_t)off, buf, want);
        if (got < 0) { fs_close_read(r); return SMP_GERR(FS_ERR_READ_FAILED); }
    }
    fs_close_read(r);
    cbor_kv_uint(e, "off", off);
    cbor_kv_bstr(e, "data", buf, (size_t)got);
    if (off == 0) {
        cbor_kv_uint(e, "len", size);
        size_t nlen = strlen(name);
        if (nlen > 3 && name[nlen - 3] == '.' &&
            (name[nlen - 2] == 'g' || name[nlen - 2] == 'G') &&
            (name[nlen - 1] == 'z' || name[nlen - 1] == 'Z') &&
            got >= 2 && buf[0] == 0x1fu && buf[1] == 0x8bu) {
            cbor_kv_tstr(e, "enc", "gzip");
        }
    }
    return 0;
}

static int h_upload(const smp_req_t *req, cbor_enc_t *e) {
    char name[FS_PATH_MAX + 1];
    if (!map_name(req, name, sizeof name, false)) return SMP_GERR(FS_ERR_INVALID_NAME);
    uint64_t off = 0, len = 0;
    if (!cbor_get_uint(req->payload, req->plen, "off", &off)) return MGMT_ERR_EINVAL;
    const uint8_t *data = NULL;
    size_t dlen = 0;
    cbor_get_bstr(req->payload, req->plen, "data", &data, &dlen);
    uint32_t now = now_ms();

    if (off == 0) {
        if (!cbor_get_uint(req->payload, req->plen, "len", &len)) return MGMT_ERR_EINVAL;
        if (len > FS_FILE_MAX) return SMP_GERR(FS_ERR_WRITE_FAILED);
        if (fs_is_dir(name)) return SMP_GERR(FS_ERR_IS_DIRECTORY);
        abort_write();
        memset(&wr, 0, sizeof wr);
        wr.active = true;
        strcpy(wr.name, name);
        wr.expected = (uint32_t)len;
        wr.off = 0;
        wr.last_ms = now;
        if (len < BTGD_HDR_BASE_LEN) {
            /* Too small to be a BTGD delta -> open directly as a regular file. */
            wr.decided = true;
            wr.is_delta = false;
            wr.w = fs_open_write(wr.name);
            if (!wr.w) { wr.active = false; return SMP_GERR(FS_ERR_OPEN_FAILED); }
        }
    } else if (!wr.active || strcmp(wr.name, name) != 0) {
        return SMP_GERR(FS_ERR_OFFSET_NOT_VALID);
    } else if (off != wr.off) {
        cbor_kv_uint(e, "len", wr.off);
        return SMP_GERR(FS_ERR_OFFSET_NOT_VALID);
    }

    if (dlen && data) {
        if (wr.off + dlen > wr.expected) { abort_write(); return SMP_GERR(FS_ERR_WRITE_FAILED); }
        const uint8_t *p = data;
        size_t rem = dlen;

        if (!wr.decided) {
            size_t need = 4 - wr.peek_fill;
            size_t take = rem < need ? rem : need;
            memcpy(wr.peek + wr.peek_fill, p, take);
            wr.peek_fill += take;
            p += take;
            rem -= take;
            if (wr.peek_fill == 4) {
                wr.decided = true;
                if (btgd_is_magic(wr.peek)) {
                    wr.is_delta = true;
                    size_t nlen = strlen(wr.name);
                    if (nlen + 3 <= FS_PATH_MAX) {
                        memcpy(wr.tmp_name, wr.name, nlen);
                        memcpy(wr.tmp_name + nlen, ".~d", 4);
                    } else {
                        strcpy(wr.tmp_name, ".~delta.tmp");
                    }
                    delta_init(&wr.dec, fs_delta_on_hdr, fs_delta_read_base, fs_delta_write_out, NULL);
                    int rc = delta_feed(&wr.dec, wr.peek, 4);
                    if (rc != DELTA_OK) { abort_write(); return map_fs_delta_err(rc); }
                } else {
                    wr.is_delta = false;
                    wr.w = fs_open_write(wr.name);
                    if (!wr.w) { abort_write(); return SMP_GERR(FS_ERR_OPEN_FAILED); }
                    if (fs_pwrite(wr.w, wr.peek, 4) != 0) { abort_write(); return SMP_GERR(FS_ERR_WRITE_FAILED); }
                }
            }
        }
        if (rem) {
            if (wr.is_delta) {
                int rc = delta_feed(&wr.dec, p, rem);
                if (rc != DELTA_OK) { abort_write(); return map_fs_delta_err(rc); }
            } else {
                if (fs_pwrite(wr.w, p, (uint32_t)rem) != 0) { abort_write(); return SMP_GERR(FS_ERR_WRITE_FAILED); }
            }
        }
        wr.off += (uint32_t)dlen;
    }

    wr.last_ms = now;
    if (wr.off >= wr.expected) {
        if (wr.is_delta) {
            int rc = delta_finish(&wr.dec);
            if (rc != DELTA_OK) { abort_write(); return map_fs_delta_err(rc); }
            if (wr.base_rd) { fs_close_read(wr.base_rd); wr.base_rd = NULL; }
            int wc = fs_close_write(wr.w, false);
            wr.w = NULL;
            if (wc != 0) { fs_delete(wr.tmp_name); wr.active = false; return SMP_GERR(FS_ERR_WRITE_FAILED); }
            if (fs_replace(wr.tmp_name, wr.name) != 0) {
                fs_delete(wr.tmp_name);
                wr.active = false;
                return SMP_GERR(FS_ERR_WRITE_FAILED);
            }
            ESP_LOGI(TAG, "delta updated %s (%u B delta -> %u B file)",
                     wr.name, (unsigned)wr.expected, (unsigned)wr.dec.hdr.new_len);
            wr.active = false;
            pex_esp_ui_notify_path(wr.name, "write");
        } else {
            int wc = wr.w ? fs_close_write(wr.w, false) : 0;
            wr.w = NULL;
            wr.active = false;
            if (wc != 0) { fs_delete(wr.name); return SMP_GERR(FS_ERR_WRITE_FAILED); }
            pex_esp_ui_notify_path(wr.name, "write");
        }
    }
    cbor_kv_uint(e, "off", wr.off);
    return 0;
}

static int h_status(const smp_req_t *req, cbor_enc_t *e) {
    char name[FS_PATH_MAX + 1];
    if (!map_name(req, name, sizeof name, false)) return SMP_GERR(FS_ERR_INVALID_NAME);
    size_t size = 0;
    if (!fs_stat(name, &size)) return SMP_GERR(FS_ERR_NOT_FOUND);
    cbor_kv_uint(e, "len", size);
    return 0;
}

static int h_hash(const smp_req_t *req, cbor_enc_t *e) {
    char name[FS_PATH_MAX + 1];
    if (!map_name(req, name, sizeof name, false)) return SMP_GERR(FS_ERR_INVALID_NAME);
    char type[16] = "crc32";
    cbor_get_tstr(req->payload, req->plen, "type", type, sizeof type);
    bool sha = strcmp(type, "sha256") == 0;
    if (!sha && strcmp(type, "crc32") != 0) return SMP_GERR(FS_ERR_CHECKSUM_HASH_NOT_FOUND);
    uint64_t off = 0, len = 0;
    cbor_get_uint(req->payload, req->plen, "off", &off);
    cbor_get_uint(req->payload, req->plen, "len", &len);
    uint32_t size = 0;
    fs_rd_t *r = fs_open_read(name, &size);
    if (!r) return SMP_GERR(FS_ERR_NOT_FOUND);
    if (off > size) { fs_close_read(r); return SMP_GERR(FS_ERR_OFFSET_LARGER_THAN_FILE); }
    uint32_t want = len ? (uint32_t)len : (size - (uint32_t)off);
    if (off + want > size) want = size - (uint32_t)off;
    static uint8_t buf[512];
    uint32_t crc = 0;
    sha256_ctx_t sc;
    sha256_init(&sc);
    uint32_t done = 0;
    while (done < want) {
        uint32_t chunk = (want - done > sizeof buf) ? sizeof buf : (want - done);
        if (fs_pread(r, (uint32_t)off + done, buf, chunk) != (int)chunk) {
            fs_close_read(r);
            return SMP_GERR(FS_ERR_READ_FAILED);
        }
        if (sha) sha256_update(&sc, buf, chunk);
        else crc = crc32_update(crc, buf, chunk);
        done += chunk;
    }
    fs_close_read(r);
    cbor_kv_tstr(e, "type", type);
    if (off) cbor_kv_uint(e, "off", off);
    cbor_kv_uint(e, "len", done);
    if (sha) {
        uint8_t d[32];
        sha256_final(&sc, d);
        cbor_kv_bstr(e, "output", d, 32);
    } else {
        cbor_kv_uint(e, "output", crc);
    }
    return 0;
}

static int h_supported(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    cbor_tstr(e, "types");
    cbor_map_open(e);
    cbor_tstr(e, "crc32");  cbor_map_open(e); cbor_kv_uint(e, "format", 0); cbor_kv_uint(e, "size", 4);  cbor_close(e);
    cbor_tstr(e, "sha256"); cbor_map_open(e); cbor_kv_uint(e, "format", 1); cbor_kv_uint(e, "size", 32); cbor_close(e);
    cbor_close(e);
    return 0;
}

static int h_close(const smp_req_t *req, cbor_enc_t *e) {
    (void)req; (void)e;
    abort_write();
    return 0;
}

/* Extension ID 5 (read): directory listing with pagination. */
typedef struct {
    cbor_enc_t *e;
    uint32_t skip;
    uint32_t seen;
    uint32_t emitted;
    size_t cap_lim;
    bool more;
} list_ctx_t;

static void list_cb(const char *name, bool is_dir, size_t size, void *v) {
    list_ctx_t *c = v;
    if (c->seen < c->skip) { c->seen++; return; }
    c->seen++;
    /* Keep response comfortably below SMP_BUF (1600) or caller's max cap. */
    if (c->e->len + strlen(name) + 48 > c->cap_lim) {
        c->more = true;
        return;
    }
    cbor_map_open(c->e);
    cbor_kv_tstr(c->e, "name", name);
    cbor_kv_bool(c->e, "dir", is_dir);
    cbor_kv_uint(c->e, "size", (uint64_t)size);
    cbor_close(c->e);
    c->emitted++;
}

static int h_list(const smp_req_t *req, cbor_enc_t *e) {
    char dir[FS_PATH_MAX + 1];
    if (!map_name(req, dir, sizeof dir, true)) return SMP_GERR(FS_ERR_INVALID_NAME);
    if (dir[0] && !fs_is_dir(dir)) return SMP_GERR(FS_ERR_NOT_FOUND);
    uint64_t off = 0, lim = 0;
    cbor_get_uint(req->payload, req->plen, "off", &off);
    cbor_get_uint(req->payload, req->plen, "max", &lim);
    size_t cap_lim = e->cap > 64 ? e->cap - 64 : e->cap;
    if (lim >= 64 && lim < cap_lim) cap_lim = (size_t)lim;
    list_ctx_t ctx = { .e = e, .skip = (uint32_t)off, .cap_lim = cap_lim };
    cbor_tstr(e, "files");
    cbor_array_open(e);
    if (fs_list_dir(dir, list_cb, &ctx) < 0) return SMP_GERR(FS_ERR_NOT_FOUND);
    cbor_close(e);
    cbor_kv_bool(e, "more", ctx.more);
    cbor_kv_uint(e, "next", off + ctx.emitted);
    return 0;
}

/* Extension ID 6 (write): delete file or empty directory. */
static int h_delete(const smp_req_t *req, cbor_enc_t *e) {
    (void)e;
    char name[FS_PATH_MAX + 1];
    if (!map_name(req, name, sizeof name, false)) return SMP_GERR(FS_ERR_INVALID_NAME);
    int rc = fs_delete(name);
    if (rc != 0) return SMP_GERR(FS_ERR_DELETE_FAILED);
    return 0;
}

/* Extension ID 7 (write): create directory and its parents. */
static int h_mkdir(const smp_req_t *req, cbor_enc_t *e) {
    (void)e;
    char name[FS_PATH_MAX + 1];
    if (!map_name(req, name, sizeof name, false)) return SMP_GERR(FS_ERR_INVALID_NAME);
    int rc = fs_mkdir_p(name);
    if (rc != 0 || !fs_is_dir(name)) return SMP_GERR(FS_ERR_WRITE_FAILED);
    return 0;
}

/* Extension ID 8 (write): rename file or directory. */
static int h_rename(const smp_req_t *req, cbor_enc_t *e) {
    (void)e;
    char from[FS_PATH_MAX + 1], to[FS_PATH_MAX + 1];
    if (!map_path_key(req, "from", from, sizeof from, false) ||
        !map_path_key(req, "to", to, sizeof to, false)) {
        return SMP_GERR(FS_ERR_INVALID_NAME);
    }
    if (!fs_stat(from, NULL) && !fs_is_dir(from)) {
        return SMP_GERR(FS_ERR_NOT_FOUND);
    }
    int rc = fs_rename(from, to);
    if (rc != 0) return SMP_GERR(FS_ERR_WRITE_FAILED);
    pex_esp_ui_notify_path(to, "rename");
    return 0;
}

void smp_fs_tick(uint32_t now) {
    if (wr.active && (uint32_t)(now - wr.last_ms) > FS_IDLE_CLOSE_MS) {
        ESP_LOGW(TAG, "upload of %s abandoned at %u bytes", wr.name, (unsigned)wr.off);
        abort_write();
    }
}

const smp_cmd_t smp_fs_cmds[] = {
    { SMP_GROUP_FS, 0, false, h_download },
    { SMP_GROUP_FS, 0, true,  h_upload },
    { SMP_GROUP_FS, 1, false, h_status },
    { SMP_GROUP_FS, 2, false, h_hash },
    { SMP_GROUP_FS, 3, false, h_supported },
    { SMP_GROUP_FS, 4, true,  h_close },
    { SMP_GROUP_FS, 5, false, h_list },
    { SMP_GROUP_FS, 6, true,  h_delete },
    { SMP_GROUP_FS, 7, true,  h_mkdir },
    { SMP_GROUP_FS, 8, true,  h_rename },
    { 0, 0, false, NULL },
};
