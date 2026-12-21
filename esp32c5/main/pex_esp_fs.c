/*
 * PEX Group 10 (fs v1.0) on ESP32-C5 / ESP32-C6.
 *
 * Supports:
 *   - "lfs:/<path>" (and bare relative paths mapped to LittleFS, refusing
 *     ".." traversal and the private "cfg/" directory).
 *   - "psram:/<name>" read-only virtual volume backed by psram_esp_cache_*
 *     (matching RP2350 src/pex/pex_gw_fs.c). Returns PEX_ENOTSUP when PSRAM
 *     is absent and PEX_ENOENT when a cache entry does not exist.
 *   - "sd:/..." cleanly returns PEX_ENOTSUP (no SD card on C5/C6).
 *
 * All operations complete synchronously; open handles owned by a module are
 * closed automatically on unload via pex_esp_fs_unload().
 */
#include "pex_esp_groups.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#if CONFIG_BTGW_SD_SPI
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sd_c5.h"
#endif

#include "fs_lfs.h"
#include "lfs.h"
#include "psram_esp.h"

#define PEX_FS_FILES    8
#define PEX_FS_PATH_MAX 128
#define PEX_FS_SEG_MAX  64

enum {
    VOL_NONE  = 0,
    VOL_LFS   = 1,
    VOL_SD    = 2,
    VOL_PSRAM = 3,
};

typedef struct {
    bool           used;
    pex_mod_t     *mod;
    int            vol;
    fs_file_t     *lf;
#if CONFIG_BTGW_SD_SPI
    FILE          *sf;
#endif
    const uint8_t *pmem;
    uint32_t       size;
    uint32_t       pos;
} pfile_t;

#if CONFIG_BTGW_SD_SPI
static int posix_err(int e) {
    switch (e) {
        case ENOENT:    return PEX_ENOENT;
        case EEXIST:    return PEX_EEXIST;
        case ENOSPC:
        case ENOMEM:    return PEX_ENOMEM;
        case ENOTEMPTY:
        case EBUSY:     return PEX_EBUSY;
        case EINVAL:
        case EISDIR:
        case ENOTDIR:
        case ENAMETOOLONG:
        case EBADF:     return PEX_EINVAL;
        default:        return PEX_EIO;
    }
}

static int sd_mkdir_p(const char *rel) {
    char tmp[PEX_FS_PATH_MAX + 1];
    size_t n = strlen(rel);
    if (n == 0u || n >= sizeof tmp) { return PEX_EINVAL; }
    memcpy(tmp, rel, n + 1u);
    for (char *p = tmp; ; p++) {
        if (*p == '/' || *p == '\0') {
            char saved = *p;
            *p = '\0';
            if (tmp[0]) {
                char full[PEX_FS_PATH_MAX + 16];
                if (!sd_c5_vfs_path(tmp, full, sizeof full)) { return PEX_EINVAL; }
                struct stat st;
                if (stat(full, &st) == 0) {
                    if (!S_ISDIR(st.st_mode)) { return PEX_EEXIST; }
                } else if (mkdir(full, 0755) != 0 && errno != EEXIST) {
                    return posix_err(errno);
                }
            }
            *p = saved;
            if (!saved) { break; }
        }
    }
    return PEX_OK;
}
#endif

static pfile_t s_files[PEX_FS_FILES];

static int lfs_err(int rc) {
    if (rc >= 0) { return rc; }
    switch (rc) {
        case LFS_ERR_NOENT:       return PEX_ENOENT;
        case LFS_ERR_EXIST:       return PEX_EEXIST;
        case LFS_ERR_NOSPC:       return PEX_ENOMEM;
        case LFS_ERR_NOMEM:       return PEX_ENOMEM;
        case LFS_ERR_NOTEMPTY:    return PEX_EBUSY;
        case LFS_ERR_INVAL:
        case LFS_ERR_ISDIR:
        case LFS_ERR_NOTDIR:
        case LFS_ERR_NAMETOOLONG:
        case LFS_ERR_BADF:        return PEX_EINVAL;
        default:                  return PEX_EIO;
    }
}

static bool lfs_char_ok(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '.' || c == '_' || c == '-';
}

static bool is_cfg_path(const char *rel) {
    return strcmp(rel, "cfg") == 0 || strncmp(rel, "cfg/", 4) == 0;
}

static int parse_path(const char *in, char *out, size_t cap) {
    if (!in || !out || cap < 2u) { return VOL_NONE; }
    out[0] = '\0';

    size_t len = strlen(in);
    int vol = VOL_LFS;
    size_t i = 0u;

    if (len >= 6u && memcmp(in, "psram:", 6) == 0) {
        vol = VOL_PSRAM;
        i   = 6u;
    } else if (len >= 4u && memcmp(in, "lfs:", 4) == 0) {
        vol = VOL_LFS;
        i   = 4u;
    } else if (len >= 3u && memcmp(in, "sd:", 3) == 0) {
        vol = VOL_SD;
        i   = 3u;
    } else if (strchr(in, ':') != NULL) {
        return VOL_NONE;
    }

    while (i < len && in[i] == '/') { i++; }
    size_t end = len;
    while (end > i && in[end - 1u] == '/') { end--; }
    size_t n = end - i;

    if (vol == VOL_PSRAM) {
        if (n >= cap || n > PEX_FS_PATH_MAX) { return VOL_NONE; }
        memcpy(out, in + i, n);
        out[n] = '\0';
        return VOL_PSRAM;
    }

    if (vol == VOL_SD) {
        if (n >= cap || n > PEX_FS_PATH_MAX) { return VOL_NONE; }
        memcpy(out, in + i, n);
        out[n] = '\0';
        return VOL_SD;
    }

    /* VOL_LFS: validate segments, reject "..", ".", empty segments, and "cfg/". */
    if (n > PEX_FS_PATH_MAX || n + 1u > cap) { return VOL_NONE; }
    size_t seg = 0u;
    size_t seg_start = 0u;
    for (size_t k = 0u; k < n; k++) {
        unsigned char c = (unsigned char)in[i + k];
        if (c == '/') {
            if (seg == 0u) { return VOL_NONE; }
            seg       = 0u;
            seg_start = k + 1u;
            out[k]    = '/';
            continue;
        }
        if (!lfs_char_ok(c)) { return VOL_NONE; }
        if (seg == 0u && c == '.') { return VOL_NONE; }
        if (++seg > PEX_FS_SEG_MAX) { return VOL_NONE; }
        out[k] = (char)c;
        if (k + 1u == n || in[i + k + 1u] == '/') {
            size_t sl = k + 1u - seg_start;
            if ((sl == 1u && out[seg_start] == '.') ||
                (sl == 2u && out[seg_start] == '.' && out[seg_start + 1u] == '.')) {
                return VOL_NONE;
            }
        }
    }
    out[n] = '\0';
    if (out[0] && is_cfg_path(out)) { return VOL_NONE; }
    return VOL_LFS;
}

static pfile_t *file_of(int fd) {
    if (fd < 0 || fd >= PEX_FS_FILES || !s_files[fd].used) { return NULL; }
    if (s_files[fd].mod != pex_self()) { return NULL; }
    return &s_files[fd];
}

void pex_esp_fs_unload(pex_mod_t *m) {
    if (!m) { return; }
    for (int i = 0; i < PEX_FS_FILES; i++) {
        pfile_t *f = &s_files[i];
        if (!f->used || f->mod != m) { continue; }
        if (f->vol == VOL_LFS && f->lf) {
            fs_file_close(f->lf);
        }
#if CONFIG_BTGW_SD_SPI
        if (f->vol == VOL_SD && f->sf) {
            fclose(f->sf);
        }
#endif
        memset(f, 0, sizeof *f);
    }
}

int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    char rel[PEX_FS_PATH_MAX + 1];
    int vol = parse_path(path, rel, sizeof rel);
    if (vol == VOL_NONE || mode < PEX_FS_READ || mode > PEX_FS_APPEND) {
        return PEX_EINVAL;
    }
    if (vol == VOL_SD) {
#if !CONFIG_BTGW_SD_SPI
        return PEX_ENOTSUP;
#else
        if (!sd_c5_mounted()) { return PEX_ENOENT; }
        if (!rel[0]) { return PEX_EINVAL; }
        char full[PEX_FS_PATH_MAX + 16];
        if (!sd_c5_vfs_path(rel, full, sizeof full)) { return PEX_EINVAL; }
        int fd = -1;
        for (int i = 0; i < PEX_FS_FILES; i++) {
            if (!s_files[i].used) { fd = i; break; }
        }
        if (fd < 0) { return PEX_ENOMEM; }
        const char *fmode = (mode == PEX_FS_READ) ? "rb" : (mode == PEX_FS_WRITE) ? "wb" : "ab";
        FILE *sf = fopen(full, fmode);
        if (!sf) { return posix_err(errno); }
        uint32_t sz = 0u;
        struct stat st;
        if (stat(full, &st) == 0 && st.st_size > 0) { sz = (uint32_t)st.st_size; }
        pfile_t *f = &s_files[fd];
        memset(f, 0, sizeof *f);
        f->used = true;
        f->mod  = pex_self();
        f->vol  = VOL_SD;
        f->sf   = sf;
        f->size = sz;
        f->pos  = (mode == PEX_FS_APPEND) ? sz : 0u;
        return fd;
#endif
    }

    int fd = -1;
    for (int i = 0; i < PEX_FS_FILES; i++) {
        if (!s_files[i].used) { fd = i; break; }
    }
    if (fd < 0) { return PEX_ENOMEM; }
    pfile_t *f = &s_files[fd];

    if (vol == VOL_PSRAM) {
        if (mode != PEX_FS_READ) { return PEX_ENOTSUP; }
        if (!psram_esp_available()) { return PEX_ENOTSUP; }
        if (!rel[0]) { return PEX_EINVAL; }
        uint32_t sz = 0u;
        const void *p = psram_esp_cache_map(rel, &sz);
        if (!p) { return PEX_ENOENT; }
        f->used = true;
        f->mod  = pex_self();
        f->vol  = VOL_PSRAM;
        f->lf   = NULL;
        f->pmem = (const uint8_t *)p;
        f->size = sz;
        f->pos  = 0u;
        return fd;
    }

    if (!rel[0]) { return PEX_EINVAL; }
    if (mode == PEX_FS_READ && !fs_stat(rel, NULL)) { return PEX_ENOENT; }

    int fmode = (mode == PEX_FS_READ)  ? FS_O_READ
              : (mode == PEX_FS_WRITE) ? FS_O_WRITE
                                       : FS_O_APPEND;
    fs_file_t *lf = NULL;
    int rc = fs_file_open(rel, fmode, &lf);
    if (rc < 0) { return lfs_err(rc); }

    int32_t sz = fs_file_size(lf);
    f->used = true;
    f->mod  = pex_self();
    f->vol  = VOL_LFS;
    f->lf   = lf;
    f->pmem = NULL;
    f->size = sz > 0 ? (uint32_t)sz : 0u;
    f->pos  = 0u;
    return fd;
}

int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    pfile_t *f = file_of(fd);
    if (!f || (!buf && n > 0u)) { return PEX_EINVAL; }
    if (n == 0u) { return 0; }

    if (f->vol == VOL_PSRAM) {
        if (!f->pmem || f->pos >= f->size) { return 0; }
        uint32_t avail = f->size - f->pos;
        uint32_t take  = (n < avail) ? (uint32_t)n : avail;
        if (take > 4096u) { take = 4096u; }
        memcpy(buf, f->pmem + f->pos, take);
        f->pos += take;
        return (int)take;
    }

    if (n > 4096u) { n = 4096u; }
#if CONFIG_BTGW_SD_SPI
    if (f->vol == VOL_SD) {
        if (!f->sf) { return PEX_EINVAL; }
        size_t r = fread(buf, 1, n, f->sf);
        if (r == 0u && ferror(f->sf)) { return PEX_EIO; }
        f->pos += (uint32_t)r;
        return (int)r;
    }
#endif
    return lfs_err(fs_file_read(f->lf, buf, n));
}

int pex_fs_write(int fd, const void *buf, size_t n, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    pfile_t *f = file_of(fd);
    if (!f || (!buf && n > 0u)) { return PEX_EINVAL; }
    if (f->vol == VOL_PSRAM) { return PEX_ENOTSUP; }
    if (n == 0u) { return 0; }
    if (n > 4096u) { n = 4096u; }

#if CONFIG_BTGW_SD_SPI
    if (f->vol == VOL_SD) {
        if (!f->sf) { return PEX_EINVAL; }
        size_t w = fwrite(buf, 1, n, f->sf);
        if (w == 0u && ferror(f->sf)) { return PEX_EIO; }
        fflush(f->sf);
        f->pos += (uint32_t)w;
        if (f->pos > f->size) { f->size = f->pos; }
        return (int)w;
    }
#endif

    int rc = fs_file_write(f->lf, buf, n);
    if (rc >= 0) {
        int32_t sz = fs_file_size(f->lf);
        if (sz >= 0) { f->size = (uint32_t)sz; }
    }
    return lfs_err(rc);
}

int pex_fs_seek(int fd, uint32_t pos, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    pfile_t *f = file_of(fd);
    if (!f) { return PEX_EINVAL; }

    if (f->vol == VOL_PSRAM) {
        f->pos = (pos > f->size) ? f->size : pos;
        return (int)f->pos;
    }
#if CONFIG_BTGW_SD_SPI
    if (f->vol == VOL_SD) {
        if (!f->sf) { return PEX_EINVAL; }
        if (fseek(f->sf, (long)pos, SEEK_SET) != 0) { return PEX_EIO; }
        f->pos = pos;
        return (int)pos;
    }
#endif

    int rc = fs_file_seek(f->lf, pos);
    return rc < 0 ? lfs_err(rc) : rc;
}

int32_t pex_fs_size(int fd) {
    pfile_t *f = file_of(fd);
    return f ? (int32_t)f->size : PEX_EINVAL;
}

int pex_fs_close(int fd) {
    pfile_t *f = file_of(fd);
    if (!f) { return PEX_EINVAL; }
    int rc = PEX_OK;
    if (f->vol == VOL_LFS && f->lf) {
        rc = lfs_err(fs_file_close(f->lf));
    }
#if CONFIG_BTGW_SD_SPI
    if (f->vol == VOL_SD && f->sf) {
        if (fclose(f->sf) != 0) { rc = PEX_EIO; }
    }
#endif
    memset(f, 0, sizeof *f);
    return rc < 0 ? rc : PEX_OK;
}

int pex_fs_stat(const char *path, pex_fs_entry_t *out, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    char rel[PEX_FS_PATH_MAX + 1];
    int vol = parse_path(path, rel, sizeof rel);
    if (vol == VOL_NONE) { return PEX_EINVAL; }
    if (vol == VOL_SD) {
#if !CONFIG_BTGW_SD_SPI
        return PEX_ENOTSUP;
#else
        if (!sd_c5_mounted()) { return PEX_ENOENT; }
        char full[PEX_FS_PATH_MAX + 16];
        if (!sd_c5_vfs_path(rel, full, sizeof full)) { return PEX_EINVAL; }
        struct stat st;
        if (stat(full, &st) != 0) { return posix_err(errno); }
        if (out) {
            memset(out, 0, sizeof *out);
            const char *base = strrchr(rel, '/');
            snprintf(out->name, sizeof out->name, "%.*s", (int)(sizeof out->name - 1u), base ? base + 1 : rel);
            out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
            out->size   = S_ISDIR(st.st_mode) ? 0u : (uint32_t)st.st_size;
        }
        return PEX_OK;
#endif
    }

    if (vol == VOL_PSRAM) {
        if (!psram_esp_available()) { return PEX_ENOTSUP; }
        if (!rel[0]) {
            if (out) {
                memset(out, 0, sizeof *out);
                out->is_dir = 1u;
            }
            return PEX_OK;
        }
        psram_esp_cache_info_t ci;
        if (psram_esp_cache_stat(rel, &ci) != PSRAM_OK) { return PEX_ENOENT; }
        if (out) {
            memset(out, 0, sizeof *out);
            snprintf(out->name, sizeof out->name, "%s", ci.name);
            out->is_dir = 0u;
            out->size   = ci.size;
        }
        return PEX_OK;
    }

    size_t sz = 0u;
    bool dir = (rel[0] == '\0') || fs_is_dir(rel);
    if (!dir && !fs_stat(rel, &sz)) { return PEX_ENOENT; }
    if (out) {
        memset(out, 0, sizeof *out);
        const char *base = strrchr(rel, '/');
        snprintf(out->name, sizeof out->name, "%.*s", (int)(sizeof out->name - 1u), base ? base + 1 : rel);
        out->is_dir = dir ? 1u : 0u;
        out->size   = (uint32_t)sz;
    }
    return PEX_OK;
}

typedef struct {
    pex_mod_t     *mod;
    pex_fs_list_cb each;
    void          *arg;
    bool           at_root;
    int            n;
} walk_ctx_t;

static void emit_list_entry(pex_mod_t *m, pex_fs_list_cb each, void *arg, const pex_fs_entry_t *e) {
    if (m) {
        (void)pex_call(m, (uint32_t)(uintptr_t)each, (uint32_t)(uintptr_t)arg,
                       (uint32_t)(uintptr_t)e, 0u, 0u);
    } else {
        each(arg, e);
    }
}

static void walk_cb(const char *name, bool is_dir, size_t size, void *ctx) {
    walk_ctx_t *w = (walk_ctx_t *)ctx;
    if (w->at_root && strcmp(name, "cfg") == 0) { return; }
    pex_fs_entry_t e;
    memset(&e, 0, sizeof e);
    snprintf(e.name, sizeof e.name, "%s", name);
    e.is_dir = is_dir ? 1u : 0u;
    e.size   = (uint32_t)size;
    w->n++;
    emit_list_entry(w->mod, w->each, w->arg, &e);
}

int pex_fs_list(const char *dir, pex_fs_list_cb each, void *arg) {
    char rel[PEX_FS_PATH_MAX + 1];
    int vol = parse_path(dir, rel, sizeof rel);
    if (vol == VOL_NONE || !each) { return PEX_EINVAL; }
    pex_mod_t *m = pex_self();
    if (vol == VOL_SD) {
#if !CONFIG_BTGW_SD_SPI
        return PEX_ENOTSUP;
#else
        if (!sd_c5_mounted()) { return PEX_ENOENT; }
        char full[PEX_FS_PATH_MAX + 16];
        if (!sd_c5_vfs_path(rel, full, sizeof full)) { return PEX_EINVAL; }
        DIR *dp = opendir(full);
        if (!dp) { return posix_err(errno); }
        int cnt = 0;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) { continue; }
            pex_fs_entry_t e;
            memset(&e, 0, sizeof e);
            snprintf(e.name, sizeof e.name, "%.*s", (int)(sizeof e.name - 1u), de->d_name);
            char ep[sizeof full + sizeof de->d_name + 2u];
            snprintf(ep, sizeof ep, "%s/%s", full, de->d_name);
            struct stat st;
            if (stat(ep, &st) == 0) {
                e.is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
                e.size   = S_ISDIR(st.st_mode) ? 0u : (uint32_t)st.st_size;
            }
            cnt++;
            emit_list_entry(m, each, arg, &e);
        }
        closedir(dp);
        emit_list_entry(m, each, arg, NULL);
        return cnt;
#endif
    }
    if (vol == VOL_PSRAM) {
        if (!psram_esp_available()) { return PEX_ENOTSUP; }
        int cnt = 0;
        psram_esp_cache_info_t ci;
        for (uint32_t i = 0; i < PSRAM_ESP_CACHE_MAX_ENTRIES; i++) {
            if (psram_esp_cache_list(i, &ci) != PSRAM_OK) { break; }
            pex_fs_entry_t e;
            memset(&e, 0, sizeof e);
            snprintf(e.name, sizeof e.name, "%s", ci.name);
            e.is_dir = 0u;
            e.size   = ci.size;
            cnt++;
            emit_list_entry(m, each, arg, &e);
        }
        emit_list_entry(m, each, arg, NULL);
        return cnt;
    }

    walk_ctx_t w = { .mod = m, .each = each, .arg = arg, .at_root = (rel[0] == '\0'), .n = 0 };
    if (fs_list_dir(rel, walk_cb, &w) < 0) { return PEX_ENOENT; }
    emit_list_entry(m, each, arg, NULL);
    return w.n;
}

int pex_fs_mkdir(const char *path, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    char rel[PEX_FS_PATH_MAX + 1];
    int vol = parse_path(path, rel, sizeof rel);
    if (vol == VOL_NONE || !rel[0]) { return PEX_EINVAL; }
#if CONFIG_BTGW_SD_SPI
    if (vol == VOL_SD) {
        if (!sd_c5_mounted()) { return PEX_ENOENT; }
        return sd_mkdir_p(rel);
    }
#endif
    if (vol != VOL_LFS) { return PEX_ENOTSUP; }
    if (fs_stat(rel, NULL)) { return PEX_EEXIST; }
    int rc = fs_mkdir_p(rel);
    return rc < 0 ? lfs_err(rc) : PEX_OK;
}

int pex_fs_remove(const char *path, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    char rel[PEX_FS_PATH_MAX + 1];
    int vol = parse_path(path, rel, sizeof rel);
    if (vol == VOL_NONE || !rel[0]) { return PEX_EINVAL; }
#if CONFIG_BTGW_SD_SPI
    if (vol == VOL_SD) {
        if (!sd_c5_mounted()) { return PEX_ENOENT; }
        char full[PEX_FS_PATH_MAX + 16];
        if (!sd_c5_vfs_path(rel, full, sizeof full)) { return PEX_EINVAL; }
        struct stat st;
        if (stat(full, &st) != 0) { return posix_err(errno); }
        int rc = S_ISDIR(st.st_mode) ? rmdir(full) : unlink(full);
        return rc == 0 ? PEX_OK : posix_err(errno);
    }
#endif
    if (vol != VOL_LFS) { return PEX_ENOTSUP; }
    int rc = fs_delete(rel);
    return rc < 0 ? lfs_err(rc) : PEX_OK;
}

int pex_fs_rename(const char *from, const char *to, pex_fs_cb cb, void *arg) {
    (void)cb;
    (void)arg;
    char a[PEX_FS_PATH_MAX + 1], b[PEX_FS_PATH_MAX + 1];
    int va = parse_path(from, a, sizeof a);
    int vb = parse_path(to, b, sizeof b);
    if (va == VOL_NONE || va != vb || !a[0] || !b[0]) { return PEX_EINVAL; }
#if CONFIG_BTGW_SD_SPI
    if (va == VOL_SD) {
        if (!sd_c5_mounted()) { return PEX_ENOENT; }
        char fa[PEX_FS_PATH_MAX + 16], fb[PEX_FS_PATH_MAX + 16];
        if (!sd_c5_vfs_path(a, fa, sizeof fa) || !sd_c5_vfs_path(b, fb, sizeof fb)) { return PEX_EINVAL; }
        return rename(fa, fb) == 0 ? PEX_OK : posix_err(errno);
    }
#endif
    if (va != VOL_LFS) { return PEX_ENOTSUP; }
    int rc = fs_rename(a, b);
    if (rc == 1) { return PEX_EEXIST; }
    return rc < 0 ? lfs_err(rc) : PEX_OK;
}

int pex_fs_media(pex_fs_media_t *out) {
    if (!out) { return PEX_EINVAL; }
    memset(out, 0, sizeof *out);
    uint32_t used = 0u, total = 0u;
    if (fs_usage(&used, &total, NULL, NULL, NULL) == 0) {
        out->lfs_ok    = 1;
        out->lfs_total = total;
        out->lfs_free  = total >= used ? (total - used) : 0u;
    }
#if CONFIG_BTGW_SD_SPI
    snprintf(out->sd_state, sizeof out->sd_state, "%s", sd_c5_state());
    uint64_t sd_used = 0, sd_tot = 0;
    if (sd_c5_mounted() && sd_c5_usage(&sd_used, &sd_tot)) {
        uint64_t sd_fre = sd_tot >= sd_used ? (sd_tot - sd_used) : 0ULL;
        out->sd_total = sd_tot > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)sd_tot;
        out->sd_free  = sd_fre > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)sd_fre;
    }
#else
    snprintf(out->sd_state, sizeof out->sd_state, "none");
#endif
    return PEX_OK;
}
