/* Standalone Position-Fixed (0x20002000) Thumb-1 Target LittleFS Stub.
 * Compiled into cm_lfs_stub_blob.h via pex/modules/swd/tools/build_target_stub.py.
 * Runs directly on RP2040, RP2350, EFR32MG21, or EFR32MG24 SRAM over SWD.
 */
#include <stdint.h>
#include <stddef.h>

#ifndef LFS_NO_MALLOC
#define LFS_NO_MALLOC
#endif
#ifndef LFS_NO_ASSERT
#define LFS_NO_ASSERT
#endif
#ifndef LFS_NO_DEBUG
#define LFS_NO_DEBUG
#endif
#ifndef LFS_NO_WARN
#define LFS_NO_WARN
#endif
#ifndef LFS_NO_ERROR
#define LFS_NO_ERROR
#endif
#ifndef LFS_NAME_MAX
#define LFS_NAME_MAX 64
#endif

#include "lfs.h"
#include "cm_lfs_mbox.h"

extern uint32_t __bss_start__;
extern uint32_t __bss_end__;

int32_t stub_entry(cm_lfs_mbox_t *mb);

__attribute__((section(".text.hdr"), used))
const cm_lfs_stub_hdr_t g_stub_hdr = {
    .magic     = CM_LFS_STUB_MAGIC,
    .entry     = (uint32_t)stub_entry,
    .bss_start = (uint32_t)&__bss_start__,
    .bss_end   = (uint32_t)&__bss_end__,
};

/* ---- Minimal freestanding C helpers (no libc/libgcc needed) ---- */
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) { *d++ = *s++; }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n--) { *d++ = (uint8_t)c; }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a, *pb = (const uint8_t *)b;
    while (n--) {
        if (*pa != *pb) { return (int)*pa - (int)*pb; }
        pa++; pb++;
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (s[n]) { n++; }
    return n;
}

int strcmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

char *strchr(const char *s, int c) {
    while (*s) {
        if (*s == (char)c) { return (char *)s; }
        s++;
    }
    return (c == 0) ? (char *)s : NULL;
}

size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    while (s[n] && strchr(accept, s[n])) { n++; }
    return n;
}

size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) { n++; }
    return n;
}

char *strcpy(char *dst, const char *src) {
    char *r = dst;
    while ((*dst++ = *src++) != 0) {}
    return r;
}

/* ---- Target flash backend ------------------------------------------------ */
static struct {
    cm_lfs_mbox_t     *mb;
    lfs_t              lfs;
    struct lfs_config  cfg;
    lfs_file_t         wf;
    struct lfs_file_config wf_cfg;
    uint8_t            read_buf[256];
    uint8_t            prog_buf[256];
    uint8_t            lookahead_buf[32];
    uint8_t            file_buf[256];
    uint8_t            prog_stage[256];
    uint8_t            mounted;
    uint8_t            wf_open;
    uint8_t            xip_active;
} g_st;

typedef void (*rp2_void_fn)(void);
typedef void (*rp2_erase_fn)(uint32_t addr, uint32_t count, uint32_t block_size, uint8_t cmd);
typedef void (*rp2_prog_fn)(uint32_t addr, const uint8_t *data, uint32_t count);

static void rp2_ensure_xip(int want_xip) {
    cm_lfs_mbox_t *mb = g_st.mb;
    if (want_xip && !g_st.xip_active) {
        ((rp2_void_fn)(mb->rp2_fn[4] | 1u))(); /* flush */
        ((rp2_void_fn)(mb->rp2_fn[5] | 1u))(); /* enter_xip */
        g_st.xip_active = 1u;
    } else if (!want_xip && g_st.xip_active) {
        ((rp2_void_fn)(mb->rp2_fn[0] | 1u))(); /* connect_internal_flash */
        ((rp2_void_fn)(mb->rp2_fn[1] | 1u))(); /* flash_exit_xip */
        g_st.xip_active = 0u;
    }
}

static void efr32_msc_unlock(cm_lfs_mbox_t *mb) {
    if (mb->efr32_has_clken1) {
        *(volatile uint32_t *)(mb->efr32_cmu_base + 0x1068u) = (1u << 17);
    }
    *(volatile uint32_t *)(mb->efr32_msc_base + 0x03Cu) = 0x1B71u;
    *(volatile uint32_t *)(mb->efr32_msc_base + 0x00Cu) = 1u;
}

static int bd_read(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, void *dst, lfs_size_t size) {
    cm_lfs_mbox_t *mb = g_st.mb;
    uint32_t addr = mb->flash_base + mb->fs_offset + block * c->block_size + off;
    if (mb->target_type == CM_LFS_TGT_RP2) {
        rp2_ensure_xip(1);
    }
    memcpy(dst, (const void *)addr, size);
    return 0;
}

static int bd_prog(const struct lfs_config *c, lfs_block_t block, lfs_off_t off, const void *src, lfs_size_t size) {
    cm_lfs_mbox_t *mb = g_st.mb;
    uint32_t foff = mb->fs_offset + block * c->block_size + off;
    if (mb->target_type == CM_LFS_TGT_RP2) {
        rp2_ensure_xip(0);
        const uint8_t *p = (const uint8_t *)src;
        uint32_t done = 0;
        while (done < size) {
            uint32_t chunk = size - done;
            if (chunk > sizeof g_st.prog_stage) { chunk = sizeof g_st.prog_stage; }
            memcpy(g_st.prog_stage, p + done, chunk);
            ((rp2_prog_fn)(mb->rp2_fn[3] | 1u))(foff + done, g_st.prog_stage, chunk);
            done += chunk;
        }
        return 0;
    }
    volatile uint32_t *wr_cmd = (volatile uint32_t *)(mb->efr32_msc_base + 0x010u);
    volatile uint32_t *addrb  = (volatile uint32_t *)(mb->efr32_msc_base + 0x014u);
    volatile uint32_t *wdata  = (volatile uint32_t *)(mb->efr32_msc_base + 0x018u);
    volatile uint32_t *status = (volatile uint32_t *)(mb->efr32_msc_base + 0x01Cu);
    efr32_msc_unlock(mb);
    while ((*status & 1u) != 0u) {}
    *addrb = mb->flash_base + foff;
    const uint32_t *w = (const uint32_t *)src;
    for (uint32_t i = 0; i < size / 4u; i++) {
        while ((*status & 8u) == 0u) {
            if ((*status & 6u) != 0u) { return LFS_ERR_IO; }
        }
        *wdata = w[i];
    }
    *wr_cmd = 4u;
    while ((*status & 1u) != 0u) {}
    return ((*status & 6u) != 0u) ? LFS_ERR_IO : 0;
}

static int bd_erase(const struct lfs_config *c, lfs_block_t block) {
    cm_lfs_mbox_t *mb = g_st.mb;
    uint32_t foff = mb->fs_offset + block * c->block_size;
    if (mb->target_type == CM_LFS_TGT_RP2) {
        rp2_ensure_xip(0);
        ((rp2_erase_fn)(mb->rp2_fn[2] | 1u))(foff, c->block_size, 65536u, 0xD8u);
        return 0;
    }
    volatile uint32_t *wr_cmd = (volatile uint32_t *)(mb->efr32_msc_base + 0x010u);
    volatile uint32_t *addrb  = (volatile uint32_t *)(mb->efr32_msc_base + 0x014u);
    volatile uint32_t *status = (volatile uint32_t *)(mb->efr32_msc_base + 0x01Cu);
    efr32_msc_unlock(mb);
    while ((*status & 1u) != 0u) {}
    *addrb = mb->flash_base + foff;
    *wr_cmd = 2u; /* ERASEPAGE */
    while ((*status & 1u) != 0u) {}
    return ((*status & 6u) != 0u) ? LFS_ERR_IO : 0;
}

static int bd_sync(const struct lfs_config *c) {
    (void)c;
    if (g_st.mb->target_type == CM_LFS_TGT_RP2) {
        rp2_ensure_xip(1);
    }
    return 0;
}

static void init_cfg(cm_lfs_mbox_t *mb) {
    memset(&g_st.cfg, 0, sizeof g_st.cfg);
    g_st.cfg.read = bd_read;
    g_st.cfg.prog = bd_prog;
    g_st.cfg.erase = bd_erase;
    g_st.cfg.sync = bd_sync;
    g_st.cfg.read_size = 256u;
    g_st.cfg.prog_size = 256u;
    g_st.cfg.block_size = mb->block_size ? mb->block_size : 4096u;
    g_st.cfg.block_count = mb->block_count;
    g_st.cfg.block_cycles = 500;
    g_st.cfg.cache_size = 256u;
    g_st.cfg.lookahead_size = 32u;
    g_st.cfg.name_max = LFS_NAME_MAX;
    g_st.cfg.read_buffer = g_st.read_buf;
    g_st.cfg.prog_buffer = g_st.prog_buf;
    g_st.cfg.lookahead_buffer = g_st.lookahead_buf;
}

static int close_wf(void) {
    if (!g_st.wf_open) { return 0; }
    g_st.wf_open = 0;
    return lfs_file_close(&g_st.lfs, &g_st.wf);
}

static int ensure_parent_dirs(const char *path) {
    char tmp[CM_LFS_PATH_MAX];
    size_t n = strlen(path);
    if (n >= sizeof tmp) { return LFS_ERR_NAMETOOLONG; }
    strcpy(tmp, path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            int rc = lfs_mkdir(&g_st.lfs, tmp);
            if (rc < 0 && rc != LFS_ERR_EXIST) { return rc; }
            *p = '/';
        }
    }
    return 0;
}

int32_t stub_entry(cm_lfs_mbox_t *mb) {
    if (!mb) { return -1; }
    if (mb->op == CM_LFS_OP_MOUNT || mb->op == CM_LFS_OP_FORMAT) {
        memset(&g_st, 0, sizeof g_st);
        g_st.mb = mb;
        g_st.xip_active = 1u;
        init_cfg(mb);
        if (mb->op == CM_LFS_OP_FORMAT) {
            int rc = lfs_format(&g_st.lfs, &g_st.cfg);
            if (rc < 0) {
                if (mb->target_type == CM_LFS_TGT_RP2) { rp2_ensure_xip(1); }
                mb->rc = rc;
                return rc;
            }
        }
        int rc = lfs_mount(&g_st.lfs, &g_st.cfg);
        if (rc == 0) {
            g_st.mounted = 1u;
            struct lfs_fsinfo fi;
            memset(&fi, 0, sizeof fi);
            if (lfs_fs_stat(&g_st.lfs, &fi) >= 0) {
                mb->out_len = fi.block_count;
                mb->out_type = fi.block_size;
                mb->out_total = fi.name_max;
            } else {
                mb->out_len = mb->block_count;
                mb->out_type = g_st.cfg.block_size;
                mb->out_total = g_st.cfg.name_max;
            }
        }
        if (mb->target_type == CM_LFS_TGT_RP2) { rp2_ensure_xip(1); }
        mb->rc = rc;
        return rc;
    }

    g_st.mb = mb;
    if (!g_st.mounted) { mb->rc = LFS_ERR_INVAL; return mb->rc; }

    int32_t rc = 0;
    switch (mb->op) {
    case CM_LFS_OP_UNMOUNT:
        rc = close_wf();
        if (rc == 0) { rc = lfs_unmount(&g_st.lfs); }
        g_st.mounted = 0u;
        break;
    case CM_LFS_OP_MKDIR:
        rc = ensure_parent_dirs(mb->path);
        if (rc == 0) {
            rc = lfs_mkdir(&g_st.lfs, mb->path);
            if (rc == LFS_ERR_EXIST) { rc = 0; }
        }
        break;
    case CM_LFS_OP_RM:
        rc = lfs_remove(&g_st.lfs, mb->path);
        break;
    case CM_LFS_OP_STAT: {
        struct lfs_info info;
        rc = lfs_stat(&g_st.lfs, mb->path, &info);
        if (rc == 0) {
            mb->out_len = info.size;
            mb->out_type = info.type;
        }
        break;
    }
    case CM_LFS_OP_READ: {
        lfs_file_t rf;
        struct lfs_file_config rcfg;
        memset(&rcfg, 0, sizeof rcfg);
        rcfg.buffer = g_st.file_buf;
        rc = lfs_file_opencfg(&g_st.lfs, &rf, mb->path, LFS_O_RDONLY, &rcfg);
        if (rc == 0) {
            if (mb->arg_off > 0u) {
                lfs_soff_t s = lfs_file_seek(&g_st.lfs, &rf, (lfs_soff_t)mb->arg_off, LFS_SEEK_SET);
                if (s < 0) { rc = (int32_t)s; }
            }
            if (rc >= 0) {
                uint32_t want = mb->arg_len;
                if (want > CM_LFS_BUF_SIZE) { want = CM_LFS_BUF_SIZE; }
                lfs_ssize_t got = lfs_file_read(&g_st.lfs, &rf, mb->buf, want);
                if (got < 0) { rc = (int32_t)got; }
                else { mb->out_len = (uint32_t)got; rc = 0; }
            }
            lfs_file_close(&g_st.lfs, &rf);
        }
        break;
    }
    case CM_LFS_OP_WRITE: {
        if (mb->arg_flags & 1u) {
            close_wf();
            rc = ensure_parent_dirs(mb->path);
            if (rc == 0) {
                memset(&g_st.wf_cfg, 0, sizeof g_st.wf_cfg);
                g_st.wf_cfg.buffer = g_st.file_buf;
                rc = lfs_file_opencfg(&g_st.lfs, &g_st.wf, mb->path,
                                      LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC, &g_st.wf_cfg);
                if (rc == 0) { g_st.wf_open = 1u; }
            }
        }
        if (rc == 0 && !g_st.wf_open) { rc = LFS_ERR_INVAL; }
        if (rc == 0 && mb->arg_len > 0u) {
            uint32_t wr = mb->arg_len > CM_LFS_BUF_SIZE ? CM_LFS_BUF_SIZE : mb->arg_len;
            lfs_ssize_t w = lfs_file_write(&g_st.lfs, &g_st.wf, mb->buf, wr);
            if (w < 0) { rc = (int32_t)w; }
            else if ((uint32_t)w != wr) { rc = LFS_ERR_NOSPC; }
        }
        if ((mb->arg_flags & 2u) || rc < 0) {
            int crc = close_wf();
            if (rc == 0) { rc = crc; }
        }
        break;
    }
    case CM_LFS_OP_FINISH_WR:
        rc = close_wf();
        break;
    case CM_LFS_OP_LS: {
        lfs_dir_t d;
        rc = lfs_dir_open(&g_st.lfs, &d, mb->path[0] ? mb->path : "/");
        if (rc == 0) {
            struct lfs_info info;
            uint32_t idx = 0, out_pos = 0;
            mb->out_total = 0;
            while (lfs_dir_read(&g_st.lfs, &d, &info) > 0) {
                if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0) { continue; }
                mb->out_total++;
                if (idx >= mb->arg_off && (mb->arg_len == 0u || (idx - mb->arg_off) < mb->arg_len)) {
                    uint32_t nl = (uint32_t)strlen(info.name);
                    if (nl > 250u) { nl = 250u; }
                    if (out_pos + 6u + nl <= CM_LFS_BUF_SIZE) {
                        mb->buf[out_pos++] = info.type;
                        mb->buf[out_pos++] = (uint8_t)nl;
                        uint32_t sz = info.size;
                        mb->buf[out_pos++] = (uint8_t)(sz & 0xFFu);
                        mb->buf[out_pos++] = (uint8_t)((sz >> 8) & 0xFFu);
                        mb->buf[out_pos++] = (uint8_t)((sz >> 16) & 0xFFu);
                        mb->buf[out_pos++] = (uint8_t)((sz >> 24) & 0xFFu);
                        memcpy(&mb->buf[out_pos], info.name, nl);
                        out_pos += nl;
                    }
                }
                idx++;
            }
            mb->out_len = out_pos;
            lfs_dir_close(&g_st.lfs, &d);
        }
        break;
    }
    default:
        rc = LFS_ERR_INVAL;
        break;
    }

    if (mb->target_type == CM_LFS_TGT_RP2) { rp2_ensure_xip(1); }
    mb->rc = rc;
    return rc;
}
