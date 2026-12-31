/*
 * tools/lfs_wasm_shim.c -- Freestanding LittleFS shim for browser WASM
 * (web_installer/wasm/lfs.wasm) and host C verification.
 *
 * Wraps src/fs/littlefs/lfs.c with zero heap allocation (LFS_NO_MALLOC) and
 * minimal imported NOR block-device callbacks (bd_read / bd_prog / bd_erase)
 * so the browser can inject cfg/ JSON files directly into a factory LittleFS
 * partition image before flashing over WebUSB PICOBOOT or WebSerial ESP ROM.
 */

#ifndef LFS_NO_MALLOC
#define LFS_NO_MALLOC 1
#endif
#ifndef LFS_NO_ASSERT
#define LFS_NO_ASSERT 1
#endif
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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __wasm__
/* Freestanding minimal libc routines needed by lfs.c under --target=wasm32 -nostdlib */
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    for (size_t i = 0; i < n; i++) d[i] = v;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

char *strcpy(char *dst, const char *src) {
    char *p = dst;
    while ((*p++ = *src++) != '\0') {}
    return dst;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;
    for (; *s; s++) {
        if (*s == ch) return (char *)s;
    }
    return ch == '\0' ? (char *)s : NULL;
}

size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    for (; s[n]; n++) {
        const char *a = accept;
        bool found = false;
        while (*a) {
            if (*a++ == s[n]) { found = true; break; }
        }
        if (!found) break;
    }
    return n;
}

size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    for (; s[n]; n++) {
        const char *r = reject;
        while (*r) {
            if (*r++ == s[n]) return n;
        }
    }
    return n;
}

#define LFS_WASM_IMPORT(name) __attribute__((import_module("env"), import_name(name)))
#define LFS_WASM_EXPORT(name) __attribute__((export_name(name)))
#else
#include <string.h>
#define LFS_WASM_IMPORT(name)
#define LFS_WASM_EXPORT(name)
#endif

#include "lfs.h"

/* Imported NOR flash block-device callbacks provided by JS host or C test */
extern int bd_read(uint32_t block, uint32_t off, uint8_t *buf, uint32_t size) LFS_WASM_IMPORT("bd_read");
extern int bd_prog(uint32_t block, uint32_t off, const uint8_t *buf, uint32_t size) LFS_WASM_IMPORT("bd_prog");
extern int bd_erase(uint32_t block) LFS_WASM_IMPORT("bd_erase");

/* Static buffers matching BTGW firmware geometry (cache=256, lookahead=32) */
#define SHIM_CACHE_MAX     512u
#define SHIM_LOOKAHEAD_MAX 64u
#define SHIM_XFER_SIZE     (64u * 1024u)

static lfs_t             s_lfs;
static struct lfs_config s_cfg;
static bool              s_mounted;
static uint8_t           s_read_buf[SHIM_CACHE_MAX];
static uint8_t           s_prog_buf[SHIM_CACHE_MAX];
static uint8_t           s_lookahead_buf[SHIM_LOOKAHEAD_MAX];
static uint8_t           s_file_buf[SHIM_CACHE_MAX];
static uint8_t           s_xfer_buf[SHIM_XFER_SIZE];

static int shim_bd_read(const struct lfs_config *c, lfs_block_t block,
                        lfs_off_t off, void *buffer, lfs_size_t size) {
    (void)c;
    return bd_read((uint32_t)block, (uint32_t)off, (uint8_t *)buffer, (uint32_t)size);
}

static int shim_bd_prog(const struct lfs_config *c, lfs_block_t block,
                        lfs_off_t off, const void *buffer, lfs_size_t size) {
    (void)c;
    return bd_prog((uint32_t)block, (uint32_t)off, (const uint8_t *)buffer, (uint32_t)size);
}

static int shim_bd_erase(const struct lfs_config *c, lfs_block_t block) {
    (void)c;
    return bd_erase((uint32_t)block);
}

static int shim_bd_sync(const struct lfs_config *c) {
    (void)c;
    return 0;
}

static int shim_mkdir_p(const char *path) {
    char tmp[128];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) {
        return LFS_ERR_NAMETOOLONG;
    }
    memcpy(tmp, path, len + 1u);
    for (size_t i = 0; i < len; i++) {
        if (tmp[i] != '/') continue;
        tmp[i] = '\0';
        if (tmp[0]) {
            int err = lfs_mkdir(&s_lfs, tmp);
            if (err && err != LFS_ERR_EXIST) {
                return err;
            }
        }
        tmp[i] = '/';
    }
    return 0;
}

LFS_WASM_EXPORT("lfs_shim_buf")
uint8_t *lfs_shim_buf(void) {
    return s_xfer_buf;
}

LFS_WASM_EXPORT("lfs_shim_buf_size")
uint32_t lfs_shim_buf_size(void) {
    return (uint32_t)sizeof(s_xfer_buf);
}

LFS_WASM_EXPORT("lfs_shim_mount")
int lfs_shim_mount(uint32_t block_size, uint32_t block_count,
                   uint32_t read_size, uint32_t prog_size,
                   int32_t block_cycles, int format_if_needed) {
    if (s_mounted) {
        (void)lfs_unmount(&s_lfs);
        s_mounted = false;
    }
    if (block_size == 0 || block_count == 0) {
        return LFS_ERR_INVAL;
    }
    if (read_size == 0) read_size = 256u;
    if (prog_size == 0) prog_size = 256u;
    if (block_cycles == 0) block_cycles = 500;
    uint32_t cache_sz = read_size > prog_size ? read_size : prog_size;
    if (cache_sz > SHIM_CACHE_MAX) {
        return LFS_ERR_INVAL;
    }

    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.read             = shim_bd_read;
    s_cfg.prog             = shim_bd_prog;
    s_cfg.erase            = shim_bd_erase;
    s_cfg.sync             = shim_bd_sync;
    s_cfg.read_size        = read_size;
    s_cfg.prog_size        = prog_size;
    s_cfg.block_size       = block_size;
    s_cfg.block_count      = block_count;
    s_cfg.cache_size       = cache_sz;
    s_cfg.lookahead_size   = 32u;
    s_cfg.block_cycles     = block_cycles;
    s_cfg.name_max         = LFS_NAME_MAX;
    s_cfg.read_buffer      = s_read_buf;
    s_cfg.prog_buffer      = s_prog_buf;
    s_cfg.lookahead_buffer = s_lookahead_buf;

    int err = lfs_mount(&s_lfs, &s_cfg);
    if (err != 0 && format_if_needed) {
        err = lfs_format(&s_lfs, &s_cfg);
        if (err == 0) {
            err = lfs_mount(&s_lfs, &s_cfg);
        }
    }
    if (err == 0) {
        s_mounted = true;
    }
    return err;
}

LFS_WASM_EXPORT("lfs_shim_write_file")
int lfs_shim_write_file(const char *path, const uint8_t *data, uint32_t len) {
    if (!s_mounted || !path || !path[0]) {
        return LFS_ERR_INVAL;
    }
    while (*path == '/') path++;
    if (!*path) return LFS_ERR_INVAL;

    int err = shim_mkdir_p(path);
    if (err != 0) return err;

    struct lfs_file_config fcfg;
    memset(&fcfg, 0, sizeof(fcfg));
    fcfg.buffer = s_file_buf;

    lfs_file_t file;
    err = lfs_file_opencfg(&s_lfs, &file, path,
                           LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &fcfg);
    if (err != 0) return err;

    lfs_ssize_t written = 0;
    if (len > 0) {
        written = lfs_file_write(&s_lfs, &file, data, (lfs_size_t)len);
    }
    int cerr = lfs_file_close(&s_lfs, &file);
    if (written < 0) return (int)written;
    if ((uint32_t)written != len) return LFS_ERR_IO;
    return cerr;
}

LFS_WASM_EXPORT("lfs_shim_read_file")
int lfs_shim_read_file(const char *path, uint8_t *out, uint32_t cap) {
    if (!s_mounted || !path || !path[0]) {
        return LFS_ERR_INVAL;
    }
    while (*path == '/') path++;
    if (!*path) return LFS_ERR_INVAL;

    struct lfs_file_config fcfg;
    memset(&fcfg, 0, sizeof(fcfg));
    fcfg.buffer = s_file_buf;

    lfs_file_t file;
    int err = lfs_file_opencfg(&s_lfs, &file, path, LFS_O_RDONLY, &fcfg);
    if (err != 0) return err;

    lfs_ssize_t n = lfs_file_read(&s_lfs, &file, out, (lfs_size_t)cap);
    int cerr = lfs_file_close(&s_lfs, &file);
    if (n < 0) return (int)n;
    if (cerr != 0) return cerr;
    return (int)n;
}

LFS_WASM_EXPORT("lfs_shim_unmount")
int lfs_shim_unmount(void) {
    if (!s_mounted) return 0;
    s_mounted = false;
    return lfs_unmount(&s_lfs);
}
