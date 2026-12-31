/*
 * tools/mklfs_host.c -- Host LittleFS image packer & verifier matching BTGW firmware geometry.
 *
 * Links directly against src/fs/littlefs/lfs.c and src/fs/littlefs/lfs_util.c
 * using the exact defaults from src/fs/fs.h and src/fs/fs.c:
 *   block_size     = 4096
 *   read_size      = 256
 *   prog_size      = 256
 *   cache_size     = 256
 *   lookahead_size = 32
 *   block_cycles   = 500
 *   name_max       = 64
 *
 * Build:
 *   gcc -O2 -Wall -Wextra -Werror \
 *       -I src/fs/littlefs -DLFS_NAME_MAX=64 \
 *       -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR \
 *       tools/mklfs_host.c src/fs/littlefs/lfs.c src/fs/littlefs/lfs_util.c \
 *       -o mklfs_host
 *
 * Usage:
 *   mklfs_host pack --out <img.bin> [--blocks N | --size BYTES]
 *                   [--block-size 4096] [--read-size 256] [--prog-size 256]
 *                   [--cache-size 256] [--lookahead-size 32] [--block-cycles 500]
 *                   [--name-max 64] [--dir <host_dir>:<vol_prefix>]
 *                   [--map <file_map.json>] [--json] [hostfile:volpath ...]
 *
 *   mklfs_host verify <img.bin> [--blocks N | --size BYTES]
 *                     [--block-size 4096] [--read-size 256] [--prog-size 256]
 *                     [--cache-size 256] [--lookahead-size 32] [--block-cycles 500]
 *                     [--name-max 64] [--json]
 */

#ifndef LFS_NO_DEBUG
#define LFS_NO_DEBUG 1
#endif
#ifndef LFS_NO_WARN
#define LFS_NO_WARN 1
#endif
#ifndef LFS_NO_ERROR
#define LFS_NO_ERROR 1
#endif
#ifndef LFS_NAME_MAX
#define LFS_NAME_MAX 64
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "lfs.h"

/* -------------------------------------------------------------------------
 * Compact self-contained SHA-256 (zero external library dependency)
 * ------------------------------------------------------------------------- */

typedef struct {
    uint32_t h[8];
    uint64_t total_len;
    uint8_t  buf[64];
    size_t   buf_len;
} sha256_ctx_t;

static const uint32_t SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, uint32_t n) {
    return (x >> n) | (x << (32u - n));
}

static void sha256_init(sha256_ctx_t *c) {
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u;
    c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu;
    c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->total_len = 0;
    c->buf_len = 0;
}

static void sha256_compress(sha256_ctx_t *c, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = cc; cc = b; b = a; a = temp1 + temp2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_update(sha256_ctx_t *c, const uint8_t *data, size_t len) {
    c->total_len += (uint64_t)len;
    while (len > 0) {
        size_t take = 64u - c->buf_len;
        if (take > len) { take = len; }
        memcpy(c->buf + c->buf_len, data, take);
        c->buf_len += take;
        data += take;
        len -= take;
        if (c->buf_len == 64u) {
            sha256_compress(c, c->buf);
            c->buf_len = 0;
        }
    }
}

static void sha256_final_hex(sha256_ctx_t *c, char out[65]) {
    uint64_t bits = c->total_len * 8u;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->buf_len != 56u) {
        sha256_update(c, &zero, 1);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; i++) {
        len_be[7 - i] = (uint8_t)(bits >> (i * 8));
    }
    sha256_update(c, len_be, 8);
    static const char HEX[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        for (int j = 7; j >= 0; j--) {
            out[i * 8 + (7 - j)] = HEX[(c->h[i] >> (j * 4)) & 0xFu];
        }
    }
    out[64] = '\0';
}

/* -------------------------------------------------------------------------
 * In-memory NOR-flash block device matching src/fs/fs.c
 * ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *image;
    uint32_t block_size;
    uint32_t block_count;
    bool     readonly;
} bd_ctx_t;

static int bd_read(const struct lfs_config *c, lfs_block_t block,
                   lfs_off_t off, void *buf, lfs_size_t size) {
    const bd_ctx_t *bd = (const bd_ctx_t *)c->context;
    if (block >= bd->block_count || off + size > bd->block_size) {
        return LFS_ERR_IO;
    }
    memcpy(buf, bd->image + (size_t)block * bd->block_size + off, size);
    return 0;
}

static int bd_prog(const struct lfs_config *c, lfs_block_t block,
                   lfs_off_t off, const void *buf, lfs_size_t size) {
    bd_ctx_t *bd = (bd_ctx_t *)c->context;
    if (bd->readonly || block >= bd->block_count || off + size > bd->block_size) {
        return LFS_ERR_IO;
    }
    uint8_t *dst = bd->image + (size_t)block * bd->block_size + off;
    const uint8_t *src = (const uint8_t *)buf;
    for (lfs_size_t i = 0; i < size; i++) {
        dst[i] &= src[i];
    }
    return 0;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t block) {
    bd_ctx_t *bd = (bd_ctx_t *)c->context;
    if (bd->readonly || block >= bd->block_count) {
        return LFS_ERR_IO;
    }
    memset(bd->image + (size_t)block * bd->block_size, 0xFF, bd->block_size);
    return 0;
}

static int bd_sync(const struct lfs_config *c) {
    (void)c;
    return 0;
}

/* -------------------------------------------------------------------------
 * Geometry & input entry list
 * ------------------------------------------------------------------------- */

typedef struct {
    uint32_t block_size;
    uint32_t block_count;
    bool     block_count_set;
    uint32_t read_size;
    uint32_t prog_size;
    uint32_t cache_size;
    uint32_t lookahead_size;
    int32_t  block_cycles;
    uint32_t name_max;
} geom_t;

static void geom_defaults(geom_t *g) {
    g->block_size      = 4096u;
    g->block_count     = 300u;  /* Default Pico 2 W FS_SIZE = 1200 KiB */
    g->block_count_set = false;
    g->read_size       = 256u;
    g->prog_size       = 256u;
    g->cache_size      = 256u;
    g->lookahead_size  = 32u;
    g->block_cycles    = 500;
    g->name_max        = LFS_NAME_MAX;
}

typedef struct {
    char *host_path;
    char *vol_path;
} entry_t;

typedef struct {
    entry_t *items;
    size_t   len;
    size_t   cap;
} entry_list_t;

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1u;
    char *p = (char *)malloc(n);
    if (!p) {
        fprintf(stderr, "mklfs_host: out of memory\n");
        exit(1);
    }
    memcpy(p, s, n);
    return p;
}

static void entry_list_add(entry_list_t *list, const char *host_path, const char *vol_path) {
    while (*vol_path == '/') { vol_path++; }
    if (list->len == list->cap) {
        size_t ncap = list->cap ? list->cap * 2u : 32u;
        entry_t *nitems = (entry_t *)realloc(list->items, ncap * sizeof(entry_t));
        if (!nitems) {
            fprintf(stderr, "mklfs_host: out of memory\n");
            exit(1);
        }
        list->items = nitems;
        list->cap = ncap;
    }
    list->items[list->len].host_path = xstrdup(host_path);
    list->items[list->len].vol_path  = xstrdup(vol_path);
    list->len++;
}

static void entry_list_free(entry_list_t *list) {
    for (size_t i = 0; i < list->len; i++) {
        free(list->items[i].host_path);
        free(list->items[i].vol_path);
    }
    free(list->items);
    list->items = NULL;
    list->len = list->cap = 0;
}

static int cmp_entry_vol(const void *a, const void *b) {
    const entry_t *ea = (const entry_t *)a;
    const entry_t *eb = (const entry_t *)b;
    return strcmp(ea->vol_path, eb->vol_path);
}

static int walk_host_dir(const char *host_dir, const char *vol_prefix, entry_list_t *list) {
    DIR *d = opendir(host_dir);
    if (!d) {
        fprintf(stderr, "mklfs_host: opendir(%s): %s\n", host_dir, strerror(errno));
        return -1;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        size_t hlen = strlen(host_dir) + 1u + strlen(ent->d_name) + 1u;
        char *hpath = (char *)malloc(hlen);
        if (!hpath) { closedir(d); return -1; }
        snprintf(hpath, hlen, "%s/%s", host_dir, ent->d_name);

        size_t vlen = strlen(vol_prefix) + 1u + strlen(ent->d_name) + 1u;
        char *vpath = (char *)malloc(vlen);
        if (!vpath) { free(hpath); closedir(d); return -1; }
        if (vol_prefix[0]) {
            snprintf(vpath, vlen, "%s/%s", vol_prefix, ent->d_name);
        } else {
            snprintf(vpath, vlen, "%s", ent->d_name);
        }

        struct stat st;
        if (stat(hpath, &st) != 0) {
            fprintf(stderr, "mklfs_host: stat(%s): %s\n", hpath, strerror(errno));
            free(hpath);
            free(vpath);
            closedir(d);
            return -1;
        }
        if (S_ISDIR(st.st_mode)) {
            int rc = walk_host_dir(hpath, vpath, list);
            free(hpath);
            free(vpath);
            if (rc != 0) {
                closedir(d);
                return rc;
            }
        } else if (S_ISREG(st.st_mode)) {
            entry_list_add(list, hpath, vpath);
            free(hpath);
            free(vpath);
        } else {
            free(hpath);
            free(vpath);
        }
    }
    closedir(d);
    return 0;
}

/* -------------------------------------------------------------------------
 * Minimal JSON file-map reader:
 *   Supports:
 *     1) Object: {"vol/path": "host/path", ...}
 *     2) Array:  [{"src": "host/path", "dst": "vol/path"}, ...]
 * ------------------------------------------------------------------------- */

static void skip_ws(const char **p) {
    while (**p && isspace((unsigned char)**p)) { (*p)++; }
}

static char *parse_json_string(const char **p) {
    skip_ws(p);
    if (**p != '"') { return NULL; }
    (*p)++;
    size_t cap = 64u, len = 0;
    char *out = (char *)malloc(cap);
    if (!out) { return NULL; }
    while (**p && **p != '"') {
        char ch = *(*p)++;
        if (ch == '\\') {
            char esc = *(*p)++;
            switch (esc) {
            case '"':  ch = '"';  break;
            case '\\': ch = '\\'; break;
            case '/':  ch = '/';  break;
            case 'b':  ch = '\b'; break;
            case 'f':  ch = '\f'; break;
            case 'n':  ch = '\n'; break;
            case 'r':  ch = '\r'; break;
            case 't':  ch = '\t'; break;
            default:
                free(out);
                return NULL;
            }
        }
        if (len + 2u >= cap) {
            cap *= 2u;
            char *nout = (char *)realloc(out, cap);
            if (!nout) { free(out); return NULL; }
            out = nout;
        }
        out[len++] = ch;
    }
    if (**p != '"') { free(out); return NULL; }
    (*p)++;
    out[len] = '\0';
    return out;
}

static int load_file_map_json(const char *json_path, entry_list_t *list) {
    FILE *fp = fopen(json_path, "rb");
    if (!fp) {
        fprintf(stderr, "mklfs_host: fopen(%s): %s\n", json_path, strerror(errno));
        return -1;
    }
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return -1; }
    fseek(fp, 0, SEEK_SET);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(fp); return -1; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return -1;
    }
    buf[sz] = '\0';
    fclose(fp);

    const char *p = buf;
    skip_ws(&p);
    if (*p == '{') {
        p++;
        for (;;) {
            skip_ws(&p);
            if (*p == '}') { p++; break; }
            char *vol = parse_json_string(&p);
            if (!vol) { free(buf); return -1; }
            skip_ws(&p);
            if (*p != ':') { free(vol); free(buf); return -1; }
            p++;
            char *host = parse_json_string(&p);
            if (!host) { free(vol); free(buf); return -1; }
            entry_list_add(list, host, vol);
            free(vol);
            free(host);
            skip_ws(&p);
            if (*p == ',') { p++; continue; }
            if (*p == '}') { p++; break; }
            free(buf);
            return -1;
        }
    } else if (*p == '[') {
        p++;
        for (;;) {
            skip_ws(&p);
            if (*p == ']') { p++; break; }
            if (*p != '{') { free(buf); return -1; }
            p++;
            char *src = NULL;
            char *dst = NULL;
            for (;;) {
                skip_ws(&p);
                if (*p == '}') { p++; break; }
                char *key = parse_json_string(&p);
                if (!key) { free(src); free(dst); free(buf); return -1; }
                skip_ws(&p);
                if (*p != ':') { free(key); free(src); free(dst); free(buf); return -1; }
                p++;
                char *val = parse_json_string(&p);
                if (!val) { free(key); free(src); free(dst); free(buf); return -1; }
                if (strcmp(key, "src") == 0 || strcmp(key, "host") == 0) {
                    free(src);
                    src = val;
                } else if (strcmp(key, "dst") == 0 || strcmp(key, "vol") == 0 || strcmp(key, "path") == 0) {
                    free(dst);
                    dst = val;
                } else {
                    free(val);
                }
                free(key);
                skip_ws(&p);
                if (*p == ',') { p++; continue; }
                if (*p == '}') { p++; break; }
                free(src); free(dst); free(buf);
                return -1;
            }
            if (!src || !dst) {
                fprintf(stderr, "mklfs_host: JSON array item missing src/dst\n");
                free(src); free(dst); free(buf);
                return -1;
            }
            entry_list_add(list, src, dst);
            free(src);
            free(dst);
            skip_ws(&p);
            if (*p == ',') { p++; continue; }
            if (*p == ']') { p++; break; }
            free(buf);
            return -1;
        }
    } else {
        fprintf(stderr, "mklfs_host: invalid JSON map in %s\n", json_path);
        free(buf);
        return -1;
    }

    free(buf);
    return 0;
}

/* -------------------------------------------------------------------------
 * LittleFS helpers
 * ------------------------------------------------------------------------- */

static int lfs_mkdir_p(lfs_t *lfs, const char *path) {
    char tmp[256];
    size_t n = strlen(path);
    if (n >= sizeof(tmp)) {
        return LFS_ERR_NAMETOOLONG;
    }
    memcpy(tmp, path, n + 1u);
    for (size_t i = 0; i < n; i++) {
        if (tmp[i] != '/') { continue; }
        tmp[i] = '\0';
        if (tmp[0]) {
            int err = lfs_mkdir(lfs, tmp);
            if (err && err != LFS_ERR_EXIST) { return err; }
        }
        tmp[i] = '/';
    }
    return 0;
}

static int lfs_write_file(lfs_t *lfs, const char *vol_path, const uint8_t *data, size_t len) {
    int err = lfs_mkdir_p(lfs, vol_path);
    if (err) { return err; }
    lfs_file_t f;
    err = lfs_file_open(lfs, &f, vol_path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (err) { return err; }
    lfs_ssize_t written = 0;
    if (len > 0) {
        written = lfs_file_write(lfs, &f, data, (lfs_size_t)len);
    }
    int cerr = lfs_file_close(lfs, &f);
    if (written < 0) { return (int)written; }
    if ((size_t)written != len) { return LFS_ERR_IO; }
    return cerr;
}

static void print_json_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            fputc('\\', fp);
            fputc((int)c, fp);
        } else if (c < 0x20u) {
            fprintf(fp, "\\u%04x", c);
        } else {
            fputc((int)c, fp);
        }
    }
    fputc('"', fp);
}

/* -------------------------------------------------------------------------
 * Verify traversal
 * ------------------------------------------------------------------------- */

typedef struct {
    char     *path;
    uint32_t  size;
    char      sha256[65];
} verified_file_t;

typedef struct {
    verified_file_t *items;
    size_t           len;
    size_t           cap;
} verified_list_t;

static void vlist_add(verified_list_t *vl, const char *path, uint32_t size, const char sha256[65]) {
    if (vl->len == vl->cap) {
        size_t ncap = vl->cap ? vl->cap * 2u : 32u;
        verified_file_t *ni = (verified_file_t *)realloc(vl->items, ncap * sizeof(verified_file_t));
        if (!ni) {
            fprintf(stderr, "mklfs_host: out of memory\n");
            exit(1);
        }
        vl->items = ni;
        vl->cap = ncap;
    }
    vl->items[vl->len].path = xstrdup(path);
    vl->items[vl->len].size = size;
    memcpy(vl->items[vl->len].sha256, sha256, 65u);
    vl->len++;
}

static void vlist_free(verified_list_t *vl) {
    for (size_t i = 0; i < vl->len; i++) {
        free(vl->items[i].path);
    }
    free(vl->items);
    vl->items = NULL;
    vl->len = vl->cap = 0;
}

static int cmp_vfile(const void *a, const void *b) {
    const verified_file_t *va = (const verified_file_t *)a;
    const verified_file_t *vb = (const verified_file_t *)b;
    return strcmp(va->path, vb->path);
}

static int hash_lfs_file(lfs_t *lfs, const char *path, uint32_t *out_size, char out_hex[65]) {
    lfs_file_t f;
    int err = lfs_file_open(lfs, &f, path, LFS_O_RDONLY);
    if (err) { return err; }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    uint8_t buf[4096];
    uint32_t total = 0;
    for (;;) {
        lfs_ssize_t n = lfs_file_read(lfs, &f, buf, sizeof(buf));
        if (n < 0) {
            lfs_file_close(lfs, &f);
            return (int)n;
        }
        if (n == 0) { break; }
        sha256_update(&ctx, buf, (size_t)n);
        total += (uint32_t)n;
    }
    int cerr = lfs_file_close(lfs, &f);
    if (cerr) { return cerr; }
    *out_size = total;
    sha256_final_hex(&ctx, out_hex);
    return 0;
}

static int verify_walk_dir(lfs_t *lfs, const char *dir_path, verified_list_t *vl) {
    lfs_dir_t dir;
    int err = lfs_dir_open(lfs, &dir, dir_path[0] ? dir_path : "/");
    if (err) { return err; }

    struct lfs_info info;
    for (;;) {
        int res = lfs_dir_read(lfs, &dir, &info);
        if (res < 0) {
            lfs_dir_close(lfs, &dir);
            return res;
        }
        if (res == 0) { break; }
        if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0) {
            continue;
        }
        char full[256];
        if (dir_path[0]) {
            snprintf(full, sizeof(full), "%s/%s", dir_path, info.name);
        } else {
            snprintf(full, sizeof(full), "%s", info.name);
        }
        if (info.type == LFS_TYPE_DIR) {
            err = verify_walk_dir(lfs, full, vl);
            if (err) {
                lfs_dir_close(lfs, &dir);
                return err;
            }
        } else if (info.type == LFS_TYPE_REG) {
            uint32_t sz = 0;
            char hex[65];
            err = hash_lfs_file(lfs, full, &sz, hex);
            if (err) {
                lfs_dir_close(lfs, &dir);
                return err;
            }
            if (sz != info.size) {
                fprintf(stderr, "mklfs_host: size mismatch on %s: stat=%u read=%u\n",
                        full, (unsigned)info.size, (unsigned)sz);
                lfs_dir_close(lfs, &dir);
                return LFS_ERR_CORRUPT;
            }
            vlist_add(vl, full, sz, hex);
        }
    }
    return lfs_dir_close(lfs, &dir);
}

/* -------------------------------------------------------------------------
 * Option parsing
 * ------------------------------------------------------------------------- */

static bool parse_geom_arg(int argc, char **argv, int *i, geom_t *g, uint64_t *size_bytes_opt) {
    const char *a = argv[*i];
    if (strcmp(a, "--blocks") == 0 && *i + 1 < argc) {
        g->block_count = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        g->block_count_set = true;
        return true;
    }
    if (strncmp(a, "--blocks=", 9) == 0) {
        g->block_count = (uint32_t)strtoul(a + 9, NULL, 0);
        g->block_count_set = true;
        return true;
    }
    if (strcmp(a, "--size") == 0 && *i + 1 < argc) {
        *size_bytes_opt = strtoull(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strncmp(a, "--size=", 7) == 0) {
        *size_bytes_opt = strtoull(a + 7, NULL, 0);
        return true;
    }
    if (strcmp(a, "--block-size") == 0 && *i + 1 < argc) {
        g->block_size = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strcmp(a, "--read-size") == 0 && *i + 1 < argc) {
        g->read_size = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strcmp(a, "--prog-size") == 0 && *i + 1 < argc) {
        g->prog_size = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strcmp(a, "--cache-size") == 0 && *i + 1 < argc) {
        g->cache_size = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strcmp(a, "--lookahead-size") == 0 && *i + 1 < argc) {
        g->lookahead_size = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strcmp(a, "--block-cycles") == 0 && *i + 1 < argc) {
        g->block_cycles = (int32_t)strtol(argv[++(*i)], NULL, 0);
        return true;
    }
    if (strcmp(a, "--name-max") == 0 && *i + 1 < argc) {
        g->name_max = (uint32_t)strtoul(argv[++(*i)], NULL, 0);
        return true;
    }
    return false;
}

static int init_lfs_cfg(struct lfs_config *cfg, bd_ctx_t *bd, const geom_t *g,
                        uint8_t **rbuf, uint8_t **pbuf, uint8_t **lbuf) {
    *rbuf = (uint8_t *)malloc(g->cache_size);
    *pbuf = (uint8_t *)malloc(g->cache_size);
    *lbuf = (uint8_t *)malloc(g->lookahead_size);
    if (!*rbuf || !*pbuf || !*lbuf) {
        free(*rbuf); free(*pbuf); free(*lbuf);
        return -1;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->context          = bd;
    cfg->read             = bd_read;
    cfg->prog             = bd_prog;
    cfg->erase            = bd_erase;
    cfg->sync             = bd_sync;
    cfg->read_size        = g->read_size;
    cfg->prog_size        = g->prog_size;
    cfg->block_size       = g->block_size;
    cfg->block_count      = g->block_count;
    cfg->cache_size       = g->cache_size;
    cfg->lookahead_size   = g->lookahead_size;
    cfg->block_cycles     = g->block_cycles;
    cfg->name_max         = g->name_max;
    cfg->read_buffer      = *rbuf;
    cfg->prog_buffer      = *pbuf;
    cfg->lookahead_buffer = *lbuf;
    return 0;
}

/* -------------------------------------------------------------------------
 * Subcommand: pack
 * ------------------------------------------------------------------------- */

static int cmd_pack(int argc, char **argv) {
    geom_t g;
    geom_defaults(&g);
    uint64_t size_bytes_opt = 0;
    const char *out_path = NULL;
    bool json_out = false;
    entry_list_t entries = {0};

    for (int i = 0; i < argc; i++) {
        if (parse_geom_arg(argc, argv, &i, &g, &size_bytes_opt)) {
            continue;
        }
        if ((strcmp(argv[i], "--out") == 0 || strcmp(argv[i], "-o") == 0) && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--json") == 0) {
            json_out = true;
        } else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            const char *spec = argv[++i];
            const char *colon = strchr(spec, ':');
            if (colon) {
                size_t dlen = (size_t)(colon - spec);
                char *dir = (char *)malloc(dlen + 1u);
                if (!dir) { entry_list_free(&entries); return 1; }
                memcpy(dir, spec, dlen);
                dir[dlen] = '\0';
                const char *prefix = colon + 1;
                while (*prefix == '/') { prefix++; }
                int rc = walk_host_dir(dir, prefix, &entries);
                free(dir);
                if (rc != 0) { entry_list_free(&entries); return 1; }
            } else {
                if (walk_host_dir(spec, "", &entries) != 0) {
                    entry_list_free(&entries);
                    return 1;
                }
            }
        } else if (strcmp(argv[i], "--map") == 0 && i + 1 < argc) {
            if (load_file_map_json(argv[++i], &entries) != 0) {
                entry_list_free(&entries);
                return 1;
            }
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "mklfs_host pack: unknown option: %s\n", argv[i]);
            entry_list_free(&entries);
            return 2;
        } else {
            const char *colon = strchr(argv[i], ':');
            if (!colon || colon == argv[i]) {
                fprintf(stderr, "mklfs_host pack: expected hostfile:volpath, got %s\n", argv[i]);
                entry_list_free(&entries);
                return 2;
            }
            size_t hlen = (size_t)(colon - argv[i]);
            char *host = (char *)malloc(hlen + 1u);
            if (!host) { entry_list_free(&entries); return 1; }
            memcpy(host, argv[i], hlen);
            host[hlen] = '\0';
            entry_list_add(&entries, host, colon + 1);
            free(host);
        }
    }

    if (!out_path) {
        fprintf(stderr, "mklfs_host pack: missing --out <img.bin>\n");
        entry_list_free(&entries);
        return 2;
    }
    if (size_bytes_opt > 0) {
        if (size_bytes_opt % g.block_size != 0) {
            fprintf(stderr, "mklfs_host pack: --size %llu not aligned to block-size %u\n",
                    (unsigned long long)size_bytes_opt, (unsigned)g.block_size);
            entry_list_free(&entries);
            return 2;
        }
        g.block_count = (uint32_t)(size_bytes_opt / g.block_size);
        g.block_count_set = true;
    }
    if (g.block_count < 2u || g.block_size < 256u) {
        fprintf(stderr, "mklfs_host pack: invalid geometry blocks=%u block_size=%u\n",
                (unsigned)g.block_count, (unsigned)g.block_size);
        entry_list_free(&entries);
        return 2;
    }

    if (entries.len > 1u) {
        qsort(entries.items, entries.len, sizeof(entry_t), cmp_entry_vol);
    }

    size_t img_bytes = (size_t)g.block_size * (size_t)g.block_count;
    uint8_t *image = (uint8_t *)malloc(img_bytes);
    if (!image) {
        fprintf(stderr, "mklfs_host pack: out of memory allocating %zu bytes\n", img_bytes);
        entry_list_free(&entries);
        return 1;
    }
    memset(image, 0xFF, img_bytes);

    bd_ctx_t bd = {
        .image       = image,
        .block_size  = g.block_size,
        .block_count = g.block_count,
        .readonly    = false,
    };
    struct lfs_config cfg;
    uint8_t *rbuf = NULL, *pbuf = NULL, *lbuf = NULL;
    if (init_lfs_cfg(&cfg, &bd, &g, &rbuf, &pbuf, &lbuf) != 0) {
        free(image);
        entry_list_free(&entries);
        return 1;
    }

    lfs_t lfs;
    int err = lfs_format(&lfs, &cfg);
    if (!err) { err = lfs_mount(&lfs, &cfg); }
    if (err) {
        fprintf(stderr, "mklfs_host pack: lfs format/mount failed (%d)\n", err);
        free(rbuf); free(pbuf); free(lbuf); free(image);
        entry_list_free(&entries);
        return 1;
    }

    size_t total_file_bytes = 0;
    for (size_t i = 0; i < entries.len; i++) {
        const char *hpath = entries.items[i].host_path;
        const char *vpath = entries.items[i].vol_path;
        FILE *fp = fopen(hpath, "rb");
        if (!fp) {
            fprintf(stderr, "mklfs_host pack: fopen(%s): %s\n", hpath, strerror(errno));
            err = -1;
            break;
        }
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz < 0) { fclose(fp); err = -1; break; }
        uint8_t *data = (uint8_t *)malloc((size_t)sz + 1u);
        if (!data) { fclose(fp); err = -1; break; }
        if (sz > 0 && fread(data, 1, (size_t)sz, fp) != (size_t)sz) {
            fprintf(stderr, "mklfs_host pack: fread(%s) failed\n", hpath);
            free(data);
            fclose(fp);
            err = -1;
            break;
        }
        fclose(fp);

        err = lfs_write_file(&lfs, vpath, data, (size_t)sz);
        free(data);
        if (err) {
            fprintf(stderr, "mklfs_host pack: write %s -> %s failed (%d)\n", hpath, vpath, err);
            break;
        }
        total_file_bytes += (size_t)sz;
    }

    lfs_ssize_t used_blocks = (err == 0) ? lfs_fs_size(&lfs) : -1;
    int uerr = lfs_unmount(&lfs);
    if (err == 0 && uerr != 0) {
        fprintf(stderr, "mklfs_host pack: lfs_unmount failed (%d)\n", uerr);
        err = uerr;
    }

    if (err == 0) {
        FILE *out = fopen(out_path, "wb");
        if (!out || fwrite(image, 1, img_bytes, out) != img_bytes) {
            fprintf(stderr, "mklfs_host pack: write %s: %s\n", out_path, strerror(errno));
            if (out) { fclose(out); }
            err = 1;
        } else {
            fclose(out);
        }
    }

    if (err == 0) {
        if (json_out) {
            printf("{\"ok\":true,\"out\":");
            print_json_escaped(stdout, out_path);
            printf(",\"image_bytes\":%zu,\"block_size\":%u,\"block_count\":%u,"
                   "\"used_blocks\":%ld,\"files\":%zu,\"total_file_bytes\":%zu}\n",
                   img_bytes, (unsigned)g.block_size, (unsigned)g.block_count,
                   (long)used_blocks, entries.len, total_file_bytes);
        } else {
            fprintf(stderr, "mklfs_host: packed %zu files (%zu B) into %s (%zu B, %ld/%u blocks used)\n",
                    entries.len, total_file_bytes, out_path, img_bytes,
                    (long)used_blocks, (unsigned)g.block_count);
        }
    }

    free(rbuf); free(pbuf); free(lbuf); free(image);
    entry_list_free(&entries);
    return err == 0 ? 0 : 1;
}

/* -------------------------------------------------------------------------
 * Subcommand: verify
 * ------------------------------------------------------------------------- */

static int cmd_verify(int argc, char **argv) {
    geom_t g;
    geom_defaults(&g);
    uint64_t size_bytes_opt = 0;
    const char *in_path = NULL;
    bool json_out = false;

    for (int i = 0; i < argc; i++) {
        if (parse_geom_arg(argc, argv, &i, &g, &size_bytes_opt)) {
            continue;
        }
        if ((strcmp(argv[i], "--in") == 0 || strcmp(argv[i], "-i") == 0) && i + 1 < argc) {
            in_path = argv[++i];
        } else if (strcmp(argv[i], "--json") == 0) {
            json_out = true;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "mklfs_host verify: unknown option: %s\n", argv[i]);
            return 2;
        } else if (!in_path) {
            in_path = argv[i];
        } else {
            fprintf(stderr, "mklfs_host verify: unexpected argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (!in_path) {
        fprintf(stderr, "mklfs_host verify: missing image path\n");
        return 2;
    }

    FILE *fp = fopen(in_path, "rb");
    if (!fp) {
        fprintf(stderr, "mklfs_host verify: fopen(%s): %s\n", in_path, strerror(errno));
        return 1;
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || ((size_t)sz % g.block_size) != 0) {
        fprintf(stderr, "mklfs_host verify: file size %ld is not a positive multiple of block_size %u\n",
                sz, (unsigned)g.block_size);
        fclose(fp);
        return 1;
    }

    uint32_t file_blocks = (uint32_t)((size_t)sz / g.block_size);
    if (size_bytes_opt > 0) {
        if ((size_t)sz != (size_t)size_bytes_opt) {
            fprintf(stderr, "mklfs_host verify: file size %ld != --size %llu\n",
                    sz, (unsigned long long)size_bytes_opt);
            fclose(fp);
            return 1;
        }
        g.block_count = file_blocks;
        g.block_count_set = true;
    } else if (g.block_count_set) {
        if (file_blocks != g.block_count) {
            fprintf(stderr, "mklfs_host verify: file blocks %u != --blocks %u\n",
                    (unsigned)file_blocks, (unsigned)g.block_count);
            fclose(fp);
            return 1;
        }
    } else {
        g.block_count = file_blocks;
    }

    uint8_t *image = (uint8_t *)malloc((size_t)sz);
    if (!image) {
        fclose(fp);
        return 1;
    }
    if (fread(image, 1, (size_t)sz, fp) != (size_t)sz) {
        fprintf(stderr, "mklfs_host verify: fread failed\n");
        free(image);
        fclose(fp);
        return 1;
    }
    fclose(fp);

    bd_ctx_t bd = {
        .image       = image,
        .block_size  = g.block_size,
        .block_count = g.block_count,
        .readonly    = true,
    };
    struct lfs_config cfg;
    uint8_t *rbuf = NULL, *pbuf = NULL, *lbuf = NULL;
    if (init_lfs_cfg(&cfg, &bd, &g, &rbuf, &pbuf, &lbuf) != 0) {
        free(image);
        return 1;
    }

    lfs_t lfs;
    int err = lfs_mount(&lfs, &cfg);
    if (err) {
        fprintf(stderr, "mklfs_host verify: lfs_mount failed (%d)\n", err);
        free(rbuf); free(pbuf); free(lbuf); free(image);
        return 1;
    }

    struct lfs_fsinfo fi;
    memset(&fi, 0, sizeof(fi));
    err = lfs_fs_stat(&lfs, &fi);
    if (err) {
        fprintf(stderr, "mklfs_host verify: lfs_fs_stat failed (%d)\n", err);
        lfs_unmount(&lfs);
        free(rbuf); free(pbuf); free(lbuf); free(image);
        return 1;
    }

    lfs_ssize_t used_blocks = lfs_fs_size(&lfs);
    verified_list_t vl = {0};
    err = verify_walk_dir(&lfs, "", &vl);
    int uerr = lfs_unmount(&lfs);
    if (err == 0 && uerr != 0) { err = uerr; }

    if (err == 0) {
        if (vl.len > 1u) {
            qsort(vl.items, vl.len, sizeof(verified_file_t), cmp_vfile);
        }
        if (json_out) {
            printf("{\"ok\":true,\"block_size\":%u,\"block_count\":%u,\"name_max\":%u,"
                   "\"used_blocks\":%ld,\"files\":[",
                   (unsigned)fi.block_size, (unsigned)fi.block_count,
                   (unsigned)fi.name_max, (long)used_blocks);
            for (size_t i = 0; i < vl.len; i++) {
                if (i > 0) { fputc(',', stdout); }
                printf("{\"path\":");
                print_json_escaped(stdout, vl.items[i].path);
                printf(",\"size\":%u,\"sha256\":\"%s\"}",
                       (unsigned)vl.items[i].size, vl.items[i].sha256);
            }
            printf("]}\n");
        } else {
            printf("LittleFS OK: %u blocks x %u B (used %ld, name_max %u, files %zu)\n",
                   (unsigned)fi.block_count, (unsigned)fi.block_size,
                   (long)used_blocks, (unsigned)fi.name_max, vl.len);
            for (size_t i = 0; i < vl.len; i++) {
                printf("  %s  %8u  %s\n",
                       vl.items[i].sha256, (unsigned)vl.items[i].size, vl.items[i].path);
            }
        }
    } else {
        fprintf(stderr, "mklfs_host verify: traversal failed (%d)\n", err);
    }

    vlist_free(&vl);
    free(rbuf); free(pbuf); free(lbuf); free(image);
    return err == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "Usage:\n"
                "  %s pack --out <img.bin> [--blocks N|--size BYTES] [--dir host:vol] [--map map.json] [--json] [host:vol ...]\n"
                "  %s verify <img.bin> [--blocks N|--size BYTES] [--json]\n",
                argv[0], argv[0]);
        return 2;
    }
    if (strcmp(argv[1], "pack") == 0) {
        return cmd_pack(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "verify") == 0) {
        return cmd_verify(argc - 2, argv + 2);
    }
    fprintf(stderr, "mklfs_host: unknown subcommand '%s' (expected 'pack' or 'verify')\n", argv[1]);
    return 2;
}
