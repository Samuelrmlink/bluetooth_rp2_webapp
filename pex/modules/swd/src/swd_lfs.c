#include "pex.h"

#ifdef CONFIG_SWD_TARGET_LFS

#include "lfs.h"
#include "swd_lfs.h"
#include "cm_debug.h"
#ifdef CONFIG_SWD_FLASHER_STUB
#include "targets/cm_lfs_mbox.h"
#include "targets/cm_lfs_stub_blob.h"
#endif

/* littlefs uses strspn/strcspn; provide freestanding definitions when built as a PEX module */
#ifndef PEX_HOST_SIDE
static int char_in(char c, const char *set) {
    while (*set) {
        if (*set++ == c) { return 1; }
    }
    return 0;
}

size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    while (s[n] && char_in(s[n], accept)) { n++; }
    return n;
}

size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    while (s[n] && !char_in(s[n], reject)) { n++; }
    return n;
}

char *strcpy(char *dst, const char *src) {
    char *d = dst;
    while ((*d++ = *src++) != 0) {}
    return dst;
}
#endif

#ifdef LFS_CONFIG
uint32_t lfs_crc(uint32_t crc, const void *buffer, size_t size) {
    static const uint32_t rtable[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu,
    };
    const uint8_t *data = (const uint8_t *)buffer;
    for (size_t i = 0; i < size; i++) {
        crc = (crc >> 4) ^ rtable[(crc ^ (data[i] >> 0)) & 0xfu];
        crc = (crc >> 4) ^ rtable[(crc ^ (data[i] >> 4)) & 0xfu];
    }
    return crc;
}
#endif

#define SWD_LFS_CACHE_SZ  256u
#define SWD_LFS_LOOK_SZ   64u
#define SWD_LFS_IO_SZ     256u
#define SWD_LFS_BLK_SLOTS 2
#define SWD_LFS_PG_SLOTS  32

static struct {
    adiv5_ctx_t             *dap;
    const swd_target_ops_t  *tgt;
    const swd_target_info_t *tinfo;
    lfs_t                    lfs;
    struct lfs_config        cfg;
    uint32_t                 flash_off;
    uint32_t                 block_size;
    uint32_t                 block_count;
    uint32_t                 name_max;
    uint8_t                 *read_buf;
    uint8_t                 *prog_buf;
    uint8_t                 *look_buf;
    uint8_t                 *file_buf;
    uint8_t                 *blk_buf[SWD_LFS_BLK_SLOTS];
    lfs_block_t              blk_num[SWD_LFS_BLK_SLOTS];
    uint8_t                  blk_valid[SWD_LFS_BLK_SLOTS];
    uint8_t                  blk_age[SWD_LFS_BLK_SLOTS];
    uint8_t                  blk_seq;
    uint8_t                 *pg_pool;
    lfs_block_t              pg_blk[SWD_LFS_PG_SLOTS];
    uint16_t                 pg_off[SWD_LFS_PG_SLOTS];
    uint8_t                  pg_valid[SWD_LFS_PG_SLOTS];
    uint32_t                 pg_age[SWD_LFS_PG_SLOTS];
    uint32_t                 pg_seq;
    lfs_file_t               wr_file;
    struct lfs_file_config   file_cfg;
    char                     wr_path[128];
    uint32_t                 wr_pos;
    uint8_t                  wr_open;
    uint8_t                  last_valid;
    lfs_block_t              last_blk;
    lfs_off_t                last_off;
    lfs_size_t               last_len;
    uint8_t                  last_buf[SWD_LFS_CACHE_SZ];
#ifdef LFS_COOPERATIVE_MOUNT
    lfs_mount_cursor_t       mnt_cur;
#endif
    uint32_t                 mount_gen;
    uint32_t                 mount_steps;
    int32_t                  mount_err;
    int                      mount_tid;
    uint8_t                  mounting;
    uint8_t                  mounted;
    uint8_t                  xip_dirty;
#ifdef CONFIG_SWD_FLASHER_STUB
    uint8_t                  stub_mode;
    uint8_t                  stub_fmt;
    uint8_t                  stub_busy;
    uint8_t                  stub_pending_wr_open;
    uint8_t                  stub_pending_wr_close;
    uint32_t                 stub_stack;
    uint32_t                 stub_upload_off;
    uint32_t                 stub_blocks_hint;
    uint32_t                 stub_nmax_hint;
    cm_lfs_mbox_t            stub_mb;
#endif
} s_tlfs;

static int map_lfs_err(int err);
static void close_stream_if_open(void);

#ifdef CONFIG_SWD_FLASHER_STUB
static int stub_can_use(void) {
    return s_tlfs.dap && s_tlfs.dap->connected && s_tlfs.tinfo && s_tlfs.tgt &&
           s_tlfs.tgt->fill_lfs_stub && SWD_FLASHER_STUB_ENABLED(s_tlfs.dap);
}

static int stub_rpc_start(uint32_t op, uint32_t data_bytes) {
    cm_lfs_mbox_t *mb = &s_tlfs.stub_mb;
    mb->op = op;
    mb->rc = -1;
    uint32_t wr_bytes = (uint32_t)offsetof(cm_lfs_mbox_t, buf) + data_bytes;
    uint32_t wr_words = (wr_bytes + 3u) / 4u;
    int rc = adiv5_mem_write_words(s_tlfs.dap, CM_LFS_MBOX_ADDR,
                                   (const uint32_t *)mb, wr_words);
    if (rc < 0) { return rc; }
    rc = cm_call_start(s_tlfs.dap, CM_LFS_TRAMP_ADDR, s_tlfs.stub_stack,
                       CM_LFS_STUB_ENTRY_ADDR, 1, CM_LFS_MBOX_ADDR, 0u, 0u, 0u);
    if (rc < 0) { return rc; }
    s_tlfs.stub_busy = 1u;
    return PEX_EPENDING;
}

static int stub_rpc_poll(void) {
    if (!s_tlfs.stub_busy) { return PEX_OK; }
    uint32_t r0 = 0u;
    int rc = cm_call_poll(s_tlfs.dap, &r0);
    if (rc == PEX_EPENDING) { return PEX_EPENDING; }
    s_tlfs.stub_busy = 0u;
    if (rc < 0) { return rc; }
    cm_lfs_mbox_t *mb = &s_tlfs.stub_mb;
    uint32_t res_words[4] = {0};
    rc = adiv5_mem_read_words(s_tlfs.dap, CM_LFS_MBOX_ADDR + (uint32_t)offsetof(cm_lfs_mbox_t, rc),
                              res_words, 4u);
    if (rc < 0) { return rc; }
    mb->rc        = (int32_t)res_words[0];
    mb->out_len   = res_words[1];
    mb->out_type  = res_words[2];
    mb->out_total = res_words[3];
    return map_lfs_err(mb->rc);
}

static int stub_rpc(uint32_t op, uint32_t data_bytes) {
    int rc = stub_rpc_start(op, data_bytes);
    if (rc != PEX_EPENDING) { return rc; }
    uint32_t t0 = pex_ms();
    for (;;) {
        rc = stub_rpc_poll();
        if (rc != PEX_EPENDING) { return rc; }
        if ((uint32_t)(pex_ms() - t0) >= 400u) {
            s_tlfs.stub_busy = 0u;
            return PEX_EAGAIN;
        }
    }
}

static int stub_mount_begin(uint32_t off, uint32_t blk_sz, uint32_t blocks, uint32_t nmax, int fmt) {
    memset(&s_tlfs.stub_mb, 0, sizeof s_tlfs.stub_mb);
    int rc = s_tlfs.tgt->fill_lfs_stub(s_tlfs.dap, s_tlfs.tinfo, &s_tlfs.stub_mb, &s_tlfs.stub_stack);
    if (rc < 0) { return rc; }
    rc = cm_halt(s_tlfs.dap);
    if (rc < 0) { return rc; }
    adiv5_mem_write32(s_tlfs.dap, 0xE000E180u, 0xFFFFFFFFu);
    rc = cm_write_trampoline(s_tlfs.dap, CM_LFS_TRAMP_ADDR);
    if (rc < 0) { return rc; }
    s_tlfs.stub_mb.fs_offset = off;
    s_tlfs.stub_mb.block_size = blk_sz;
    s_tlfs.stub_mb.block_count = blocks;
    s_tlfs.stub_fmt = (uint8_t)(fmt != 0);
    s_tlfs.stub_busy = 0u;
    s_tlfs.stub_upload_off = 0u;
    s_tlfs.stub_blocks_hint = blocks;
    s_tlfs.stub_nmax_hint = nmax;
    s_tlfs.flash_off = off;
    s_tlfs.block_size = blk_sz;
    s_tlfs.stub_mode = 1u;
    s_tlfs.mounting = 1u;
    s_tlfs.mount_err = 0;
    s_tlfs.mount_steps = 0;
    return PEX_OK;
}

static int stub_mount_step(void) {
    if (!s_tlfs.mounting || !s_tlfs.stub_mode) {
        return s_tlfs.mounted ? 0 : (s_tlfs.mount_err ? (int)s_tlfs.mount_err : PEX_ESTATE);
    }
    uint32_t total_words = (uint32_t)(sizeof k_cm_lfs_stub / sizeof k_cm_lfs_stub[0]);
    if (s_tlfs.stub_upload_off < total_words) {
        uint32_t nw = total_words - s_tlfs.stub_upload_off;
        if (nw > 512u) { nw = 512u; } /* 2 KiB slice per tick keeps well under PEX_SLICE_MS */
        int rc = adiv5_mem_write_words(s_tlfs.dap,
                                       CM_LFS_STUB_BASE + s_tlfs.stub_upload_off * 4u,
                                       k_cm_lfs_stub + s_tlfs.stub_upload_off, nw);
        if (rc < 0) {
            s_tlfs.mounting = 0u;
            s_tlfs.stub_mode = 0u;
            s_tlfs.mount_err = rc;
            return rc;
        }
        s_tlfs.stub_upload_off += nw;
        s_tlfs.mount_steps++;
        return 1;
    }
    if (!s_tlfs.stub_busy) {
        int rc = stub_rpc_start(s_tlfs.stub_fmt ? CM_LFS_OP_FORMAT : CM_LFS_OP_MOUNT, 0u);
        if (rc != PEX_EPENDING) {
            s_tlfs.mounting = 0u;
            s_tlfs.stub_mode = 0u;
            s_tlfs.mount_err = rc;
            return rc;
        }
        s_tlfs.mount_steps++;
        return 1;
    }
    int rc = stub_rpc_poll();
    if (rc == PEX_EPENDING) {
        s_tlfs.mount_steps++;
        return 1;
    }
    s_tlfs.mount_steps++;
    s_tlfs.mounting = 0u;
    if (rc < 0) {
        s_tlfs.stub_mode = 0u;
        s_tlfs.mount_err = rc;
        return rc;
    }
    s_tlfs.block_count = s_tlfs.stub_mb.out_len ? s_tlfs.stub_mb.out_len : s_tlfs.stub_blocks_hint;
    if (s_tlfs.stub_mb.out_type) { s_tlfs.block_size = s_tlfs.stub_mb.out_type; }
    s_tlfs.name_max = s_tlfs.stub_mb.out_total ? s_tlfs.stub_mb.out_total
                    : (s_tlfs.stub_nmax_hint ? s_tlfs.stub_nmax_hint : 64u);
    s_tlfs.mounted = 1u;
    s_tlfs.mount_err = 0;
    return 0;
}
#endif

static void close_stream_if_open(void) {
    if (s_tlfs.wr_open) {
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            stub_rpc(CM_LFS_OP_FINISH_WR, 0u);
        } else
#endif
        {
            lfs_file_close(&s_tlfs.lfs, &s_tlfs.wr_file);
        }
        s_tlfs.wr_open = 0;
        s_tlfs.wr_path[0] = 0;
        s_tlfs.wr_pos = 0;
    }
}

/* ---- helpers -------------------------------------------------------------- */
static int parse_u32_tok(const char *json, const char *path, uint32_t *out) {
    int64_t iv = 0;
    if (pex_json_int(json, path, &iv)) {
        *out = (uint32_t)iv;
        return 1;
    }
    char buf[24];
    if (!pex_json_str(json, path, buf, sizeof buf)) { return 0; }
    const char *p = buf;
    uint32_t v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        if (!*p) { return 0; }
        while (*p) {
            char c = *p++;
            uint32_t d;
            if (c >= '0' && c <= '9') { d = (uint32_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint32_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint32_t)(c - 'A' + 10); }
            else { return 0; }
            v = (v << 4) | d;
        }
    } else {
        if (!*p) { return 0; }
        while (*p) {
            if (*p < '0' || *p > '9') { return 0; }
            v = v * 10u + (uint32_t)(*p++ - '0');
        }
    }
    *out = v;
    return 1;
}

static int hex_decode_buf(const char *hex, uint8_t *out, uint32_t cap) {
    size_t n = strlen(hex);
    if ((n & 1u) != 0 || n / 2u > cap) { return PEX_EINVAL; }
    for (size_t i = 0; i < n / 2u; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 2; j++) {
            char c = hex[i * 2u + (size_t)j];
            uint8_t d;
            if (c >= '0' && c <= '9') { d = (uint8_t)(c - '0'); }
            else if (c >= 'a' && c <= 'f') { d = (uint8_t)(c - 'a' + 10); }
            else if (c >= 'A' && c <= 'F') { d = (uint8_t)(c - 'A' + 10); }
            else { return PEX_EINVAL; }
            b = (uint8_t)((b << 4) | d);
        }
        out[i] = b;
    }
    return (int)(n / 2u);
}

static int reply_msg(char *reply, size_t cap, int rc, const char *msg) {
    pex_snprintf(reply, cap, "%s", msg ? msg : "error");
    return rc < 0 ? rc : PEX_EINVAL;
}

static int map_lfs_err(int err) {
    if (err >= 0) { return PEX_OK; }
    if (err == LFS_ERR_NOENT)   { return PEX_ENOENT; }
    if (err == LFS_ERR_EXIST)   { return PEX_EEXIST; }
    if (err == LFS_ERR_NOSPC)   { return PEX_ENOSPC; }
    if (err == LFS_ERR_NOMEM)   { return PEX_ENOMEM; }
    if (err == LFS_ERR_INVAL || err == LFS_ERR_ISDIR ||
        err == LFS_ERR_NOTDIR || err == LFS_ERR_NOTEMPTY ||
        err == LFS_ERR_NAMETOOLONG) { return PEX_EINVAL; }
    return PEX_EIO;
}

/* ---- block device over SWD ------------------------------------------------ */
static int ensure_xip(void) {
    if (!s_tlfs.xip_dirty) { return 0; }
    s_tlfs.xip_dirty = 0;
    if (s_tlfs.tgt && s_tlfs.tgt->flash_finish) {
        if (s_tlfs.tgt->flash_finish(s_tlfs.dap, s_tlfs.tinfo) < 0) { return LFS_ERR_IO; }
    }
    return 0;
}

static int ensure_prep(void) {
    if (s_tlfs.xip_dirty) { return 0; }
    if (!s_tlfs.tgt || !s_tlfs.tgt->flash_prep) { return LFS_ERR_IO; }
    if (s_tlfs.tgt->flash_prep(s_tlfs.dap, s_tlfs.tinfo) < 0) { return LFS_ERR_IO; }
    s_tlfs.xip_dirty = 1;
    return 0;
}

static int cache_find_blk(lfs_block_t block) {
    for (int i = 0; i < SWD_LFS_BLK_SLOTS; i++) {
        if (s_tlfs.blk_buf[i] && s_tlfs.blk_valid[i] && s_tlfs.blk_num[i] == block) { return i; }
    }
    return -1;
}

static void cache_touch(int idx) {
    s_tlfs.blk_age[idx] = ++s_tlfs.blk_seq;
}

static int cache_alloc_slot(lfs_block_t block) {
    int idx = cache_find_blk(block);
    if (idx >= 0) { return idx; }
    int best = -1;
    uint8_t oldest = 255;
    for (int i = 0; i < SWD_LFS_BLK_SLOTS; i++) {
        if (!s_tlfs.blk_buf[i]) { continue; }
        if (!s_tlfs.blk_valid[i]) { return i; }
        /* Age delta wraps safely with uint8_t subtraction */
        uint8_t age = (uint8_t)(s_tlfs.blk_seq - s_tlfs.blk_age[i]);
        if (best < 0 || age > oldest) { best = i; oldest = age; }
    }
    return best;
}

static int pg_find(lfs_block_t block, lfs_off_t off, lfs_size_t size) {
    if (!s_tlfs.pg_pool) { return -1; }
    for (int i = 0; i < SWD_LFS_PG_SLOTS; i++) {
        if (s_tlfs.pg_valid[i] && s_tlfs.pg_blk[i] == block &&
            off >= s_tlfs.pg_off[i] && (off + size) <= (uint32_t)s_tlfs.pg_off[i] + SWD_LFS_CACHE_SZ) {
            return i;
        }
    }
    return -1;
}

static void pg_inval_block(lfs_block_t block) {
    for (int i = 0; i < SWD_LFS_PG_SLOTS; i++) {
        if (s_tlfs.pg_valid[i] && s_tlfs.pg_blk[i] == block) { s_tlfs.pg_valid[i] = 0; }
    }
}

static void pg_inval_range(lfs_block_t block, lfs_off_t off, lfs_size_t size) {
    for (int i = 0; i < SWD_LFS_PG_SLOTS; i++) {
        if (!s_tlfs.pg_valid[i] || s_tlfs.pg_blk[i] != block) { continue; }
        uint32_t p0 = s_tlfs.pg_off[i];
        uint32_t p1 = p0 + SWD_LFS_CACHE_SZ;
        if (off < p1 && (off + size) > p0) { s_tlfs.pg_valid[i] = 0; }
    }
}

static void pg_put(lfs_block_t block, lfs_off_t off, const void *data, lfs_size_t size) {
    if (!s_tlfs.pg_pool || size != SWD_LFS_CACHE_SZ || off > 0xFFFFu) { return; }
    int best = -1;
    uint32_t oldest = 0;
    for (int i = 0; i < SWD_LFS_PG_SLOTS; i++) {
        if (s_tlfs.pg_valid[i] && s_tlfs.pg_blk[i] == block && s_tlfs.pg_off[i] == (uint16_t)off) {
            best = i;
            break;
        }
        if (!s_tlfs.pg_valid[i]) {
            best = i;
            break;
        }
        uint32_t age = s_tlfs.pg_seq - s_tlfs.pg_age[i];
        if (best < 0 || age > oldest) { best = i; oldest = age; }
    }
    if (best < 0) { return; }
    memcpy(s_tlfs.pg_pool + (size_t)best * SWD_LFS_CACHE_SZ, data, SWD_LFS_CACHE_SZ);
    s_tlfs.pg_blk[best] = block;
    s_tlfs.pg_off[best] = (uint16_t)off;
    s_tlfs.pg_valid[best] = 1;
    s_tlfs.pg_age[best] = ++s_tlfs.pg_seq;
}

static int swd_bd_read(const struct lfs_config *c, lfs_block_t block,
                       lfs_off_t off, void *buffer, lfs_size_t size) {
    if (!s_tlfs.dap || !s_tlfs.dap->connected || !s_tlfs.tinfo) { return LFS_ERR_IO; }
    if (s_tlfs.last_valid && block == s_tlfs.last_blk &&
        off >= s_tlfs.last_off && (off + size) <= (s_tlfs.last_off + s_tlfs.last_len)) {
        memcpy(buffer, s_tlfs.last_buf + (off - s_tlfs.last_off), size);
        return 0;
    }
    int cidx = cache_find_blk(block);
    if (cidx >= 0) {
        cache_touch(cidx);
        memcpy(buffer, s_tlfs.blk_buf[cidx] + off, size);
        return 0;
    }
    int pidx = pg_find(block, off, size);
    if (pidx >= 0) {
        s_tlfs.pg_age[pidx] = ++s_tlfs.pg_seq;
        memcpy(buffer, s_tlfs.pg_pool + (size_t)pidx * SWD_LFS_CACHE_SZ + (off - s_tlfs.pg_off[pidx]), size);
        return 0;
    }
    if (ensure_xip() < 0) { return LFS_ERR_IO; }
    uint32_t addr = s_tlfs.tinfo->flash_base + s_tlfs.flash_off + block * c->block_size + off;
    if (adiv5_mem_read(s_tlfs.dap, addr, buffer, size) != PEX_OK) { return LFS_ERR_IO; }
    pg_put(block, off, buffer, size);
    if (size <= sizeof s_tlfs.last_buf) {
        s_tlfs.last_valid = 1;
        s_tlfs.last_blk = block;
        s_tlfs.last_off = off;
        s_tlfs.last_len = size;
        memcpy(s_tlfs.last_buf, buffer, size);
    }
    return 0;
}

static int swd_bd_prog(const struct lfs_config *c, lfs_block_t block,
                       lfs_off_t off, const void *buffer, lfs_size_t size) {
    if (!s_tlfs.dap || !s_tlfs.dap->connected || !s_tlfs.tinfo ||
        !s_tlfs.tgt || !s_tlfs.tgt->write_page) { return LFS_ERR_IO; }
    if (ensure_prep() < 0) { return LFS_ERR_IO; }
    uint32_t psz = s_tlfs.tinfo->page_size ? s_tlfs.tinfo->page_size : 256u;
    uint32_t base = s_tlfs.tinfo->flash_base + s_tlfs.flash_off + block * c->block_size + off;
    const uint8_t *src = (const uint8_t *)buffer;
    uint32_t done = 0;
    while (done < size) {
        uint32_t n = size - done;
        if (n > psz) { n = psz; }
        if (s_tlfs.tgt->write_page(s_tlfs.dap, s_tlfs.tinfo, base + done, src + done, n) < 0) {
            s_tlfs.last_valid = 0;
            int cidx = cache_find_blk(block);
            if (cidx >= 0) { s_tlfs.blk_valid[cidx] = 0; }
            return LFS_ERR_IO;
        }
        done += n;
    }
    int cidx = cache_find_blk(block);
    if (cidx >= 0 && off + size <= c->block_size) {
        memcpy(s_tlfs.blk_buf[cidx] + off, src, size);
    }
    pg_inval_range(block, off, size);
    pg_put(block, off, src, size);
    if (size <= sizeof s_tlfs.last_buf) {
        s_tlfs.last_valid = 1;
        s_tlfs.last_blk = block;
        s_tlfs.last_off = off;
        s_tlfs.last_len = size;
        memcpy(s_tlfs.last_buf, src, size);
    } else {
        s_tlfs.last_valid = 0;
    }
    return 0;
}

static int swd_bd_erase(const struct lfs_config *c, lfs_block_t block) {
    if (!s_tlfs.dap || !s_tlfs.dap->connected || !s_tlfs.tinfo ||
        !s_tlfs.tgt || !s_tlfs.tgt->erase_sector) { return LFS_ERR_IO; }
    if (s_tlfs.last_valid && s_tlfs.last_blk == block) { s_tlfs.last_valid = 0; }
    pg_inval_block(block);
    if (ensure_prep() < 0) { return LFS_ERR_IO; }
    uint32_t ssz = s_tlfs.tinfo->sector_size ? s_tlfs.tinfo->sector_size : 4096u;
    uint32_t base = s_tlfs.tinfo->flash_base + s_tlfs.flash_off + block * c->block_size;
    for (uint32_t off = 0; off < c->block_size; off += ssz) {
        if (s_tlfs.tgt->erase_sector(s_tlfs.dap, s_tlfs.tinfo, base + off) < 0) {
            int cidx = cache_find_blk(block);
            if (cidx >= 0) { s_tlfs.blk_valid[cidx] = 0; }
            return LFS_ERR_IO;
        }
    }
    int cidx = cache_alloc_slot(block);
    if (cidx >= 0) {
        memset(s_tlfs.blk_buf[cidx], 0xFF, c->block_size);
        s_tlfs.blk_valid[cidx] = 1;
        s_tlfs.blk_num[cidx] = block;
        cache_touch(cidx);
    }
    return 0;
}

static int swd_bd_sync(const struct lfs_config *c) {
    (void)c;
    /* XIP is restored at the end of each swd.lfs op and before swd_bd_read()
     * so LittleFS commits don't repeatedly toggle BootROM XIP mid-format. */
    return 0;
}

/* ---- lifecycle & buffers -------------------------------------------------- */
static void free_bufs(void) {
    if (s_tlfs.read_buf) { pex_free(s_tlfs.read_buf); s_tlfs.read_buf = NULL; }
    if (s_tlfs.prog_buf) { pex_free(s_tlfs.prog_buf); s_tlfs.prog_buf = NULL; }
    if (s_tlfs.look_buf) { pex_free(s_tlfs.look_buf); s_tlfs.look_buf = NULL; }
    if (s_tlfs.file_buf) { pex_free(s_tlfs.file_buf); s_tlfs.file_buf = NULL; }
    for (int i = 0; i < SWD_LFS_BLK_SLOTS; i++) {
        if (s_tlfs.blk_buf[i]) { pex_free(s_tlfs.blk_buf[i]); s_tlfs.blk_buf[i] = NULL; }
        s_tlfs.blk_valid[i] = 0;
        s_tlfs.blk_age[i] = 0;
    }
    if (s_tlfs.pg_pool) { pex_free(s_tlfs.pg_pool); s_tlfs.pg_pool = NULL; }
    for (int i = 0; i < SWD_LFS_PG_SLOTS; i++) {
        s_tlfs.pg_valid[i] = 0;
        s_tlfs.pg_age[i] = 0;
    }
}

static int alloc_bufs(uint32_t block_size) {
    free_bufs();
    s_tlfs.read_buf = pex_malloc(SWD_LFS_CACHE_SZ);
    s_tlfs.prog_buf = pex_malloc(SWD_LFS_CACHE_SZ);
    s_tlfs.look_buf = pex_malloc(SWD_LFS_LOOK_SZ);
    s_tlfs.file_buf = pex_malloc(SWD_LFS_CACHE_SZ);
    if (!s_tlfs.read_buf || !s_tlfs.prog_buf || !s_tlfs.look_buf || !s_tlfs.file_buf) {
        free_bufs();
        return PEX_ENOMEM;
    }
    if (block_size <= 4096u) {
        for (int i = 0; i < SWD_LFS_BLK_SLOTS; i++) {
            s_tlfs.blk_buf[i] = pex_malloc(block_size);
        }
    }
    s_tlfs.pg_pool = pex_malloc((size_t)SWD_LFS_PG_SLOTS * SWD_LFS_CACHE_SZ);
    return PEX_OK;
}

static void cfg_setup(uint32_t block_size, uint32_t block_count, uint32_t name_max) {
    memset(&s_tlfs.cfg, 0, sizeof s_tlfs.cfg);
    s_tlfs.cfg.read = swd_bd_read;
    s_tlfs.cfg.prog = swd_bd_prog;
    s_tlfs.cfg.erase = swd_bd_erase;
    s_tlfs.cfg.sync = swd_bd_sync;
    s_tlfs.cfg.read_size = SWD_LFS_CACHE_SZ;
    s_tlfs.cfg.prog_size = SWD_LFS_CACHE_SZ;
    s_tlfs.cfg.block_size = block_size;
    s_tlfs.cfg.block_count = block_count;
    s_tlfs.cfg.cache_size = SWD_LFS_CACHE_SZ;
    s_tlfs.cfg.lookahead_size = SWD_LFS_LOOK_SZ;
    s_tlfs.cfg.block_cycles = 500;
    s_tlfs.cfg.name_max = name_max;
    s_tlfs.cfg.read_buffer = s_tlfs.read_buf;
    s_tlfs.cfg.prog_buffer = s_tlfs.prog_buf;
    s_tlfs.cfg.lookahead_buffer = s_tlfs.look_buf;
}

void swd_lfs_init(adiv5_ctx_t *dap, const swd_target_ops_t *tgt, const swd_target_info_t *tinfo) {
    memset(&s_tlfs, 0, sizeof s_tlfs);
    s_tlfs.dap = dap;
    s_tlfs.tgt = tgt;
    s_tlfs.tinfo = tinfo;
}

void swd_lfs_unmount(void) {
    close_stream_if_open();
    s_tlfs.mount_gen++;
    if (s_tlfs.mount_tid > 0) {
        pex_sched_cancel(s_tlfs.mount_tid);
        s_tlfs.mount_tid = 0;
    }
    s_tlfs.mounting = 0;
    s_tlfs.last_valid = 0;
    if (s_tlfs.mounted) {
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            s_tlfs.stub_busy = 0u;
            stub_rpc(CM_LFS_OP_UNMOUNT, 0u);
        } else
#endif
        {
            lfs_unmount(&s_tlfs.lfs);
        }
        s_tlfs.mounted = 0;
    }
#ifdef CONFIG_SWD_FLASHER_STUB
    s_tlfs.stub_mode = 0;
#endif
    if (s_tlfs.xip_dirty && s_tlfs.dap && s_tlfs.dap->connected) {
        ensure_xip();
    }
    s_tlfs.xip_dirty = 0;
    free_bufs();
}

int swd_lfs_is_mounted(void) { return s_tlfs.mounted != 0; }

/* ---- directory & path helpers --------------------------------------------- */
static int ensure_parent_dirs(const char *path) {
    char tmp[260];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof tmp) { return LFS_ERR_NAMETOOLONG; }
    memcpy(tmp, path, n + 1u);
    for (size_t i = 1; i < n; i++) {
        if (tmp[i] == '/') {
            tmp[i] = 0;
            if (tmp[0] != 0) {
                int err = lfs_mkdir(&s_tlfs.lfs, tmp);
                if (err && err != LFS_ERR_EXIST) { return err; }
            }
            tmp[i] = '/';
        }
    }
    return 0;
}

static int build_status_json(char *dst, size_t cap) {
    pex_jw_t w;
    pex_jw_init(&w, dst, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "mounted", s_tlfs.mounted != 0);
    pex_jw_bool(&w, "mounting", s_tlfs.mounting != 0);
    if (s_tlfs.mount_err < 0) {
        pex_jw_int(&w, "mount_err", (int64_t)s_tlfs.mount_err);
    }
    if (s_tlfs.mounted) {
        char h[12];
        pex_snprintf(h, sizeof h, "0x%08x", (unsigned)s_tlfs.flash_off);
        pex_jw_str(&w, "offset", h);
        pex_jw_int(&w, "block_size", (int64_t)s_tlfs.block_size);
        pex_jw_int(&w, "block_count", (int64_t)s_tlfs.block_count);
        pex_jw_int(&w, "name_max", (int64_t)s_tlfs.name_max);
    }
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static void finish_mount_ok(uint32_t blocks_hint, uint32_t nmax_hint) {
    struct lfs_fsinfo fi;
    memset(&fi, 0, sizeof fi);
    if (lfs_fs_stat(&s_tlfs.lfs, &fi) >= 0) {
        s_tlfs.block_count = fi.block_count;
        s_tlfs.block_size = fi.block_size;
        s_tlfs.name_max = fi.name_max;
    } else {
        s_tlfs.block_count = blocks_hint;
        s_tlfs.name_max = nmax_hint ? nmax_hint : 255u;
    }
    s_tlfs.mounted = 1;
    s_tlfs.mounting = 0;
    s_tlfs.mount_err = 0;
}

#ifdef LFS_COOPERATIVE_MOUNT
static uint32_t s_async_blocks_hint;
static uint32_t s_async_nmax_hint;

static int on_mount_step(void *arg) {
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    if (gen != s_tlfs.mount_gen || !s_tlfs.mounting) {
        s_tlfs.mount_tid = 0;
        return PEX_TASK_DONE;
    }
    if (!s_tlfs.dap || !s_tlfs.dap->connected) {
        s_tlfs.mounting = 0;
        s_tlfs.mount_tid = 0;
        s_tlfs.mount_err = PEX_ESTATE;
        free_bufs();
        return PEX_TASK_DONE;
    }
    int rc;
#ifdef CONFIG_SWD_FLASHER_STUB
    if (s_tlfs.stub_mode) {
        rc = stub_mount_step();
        s_tlfs.mount_steps++;
        if (rc > 0) {
            s_tlfs.mount_tid = pex_sched_after(1, on_mount_step, arg);
            return PEX_TASK_DONE;
        }
        s_tlfs.mount_tid = 0;
        if (rc < 0) {
            s_tlfs.mounting = 0;
            s_tlfs.stub_mode = 0;
            s_tlfs.mount_err = rc;
        }
        return PEX_TASK_DONE;
    }
#endif
    rc = lfs_mount_step(&s_tlfs.lfs, &s_tlfs.mnt_cur);
    s_tlfs.mount_steps++;
    if (rc > 0) {
        s_tlfs.mount_tid = pex_sched_after(1, on_mount_step, arg);
        return PEX_TASK_DONE;
    }
    s_tlfs.mount_tid = 0;
    if (rc < 0) {
        s_tlfs.mounting = 0;
        s_tlfs.mount_err = map_lfs_err(rc);
        free_bufs();
        return PEX_TASK_DONE;
    }
    finish_mount_ok(s_async_blocks_hint, s_async_nmax_hint);
    return PEX_TASK_DONE;
}
#endif

static int mount_or_format(const char *params, int force_fmt, char *reply, size_t cap) {
    if (!s_tlfs.dap || !s_tlfs.dap->connected || !s_tlfs.tinfo) {
        return reply_msg(reply, cap, PEX_ESTATE, "not connected");
    }
    uint32_t off = 0;
    if (!parse_u32_tok(params, "offset", &off) && !parse_u32_tok(params, "addr", &off)) {
        return reply_msg(reply, cap, PEX_EINVAL, "need offset");
    }
    if (s_tlfs.tinfo->flash_base && off >= s_tlfs.tinfo->flash_base) {
        off -= s_tlfs.tinfo->flash_base;
    }

    uint32_t blk_sz = 4096u;
    parse_u32_tok(params, "block_size", &blk_sz);
    if (blk_sz < SWD_LFS_CACHE_SZ || (blk_sz % SWD_LFS_CACHE_SZ) != 0u) {
        return reply_msg(reply, cap, PEX_EINVAL, "invalid block_size");
    }

    uint32_t blocks = 0;
    if (!parse_u32_tok(params, "blocks", &blocks)) {
        uint32_t sz = 0;
        if (parse_u32_tok(params, "size", &sz)) { blocks = sz / blk_sz; }
    }

    int fmt = force_fmt;
    pex_json_bool(params, "format", &fmt);
    if (fmt && blocks == 0u) {
        return reply_msg(reply, cap, PEX_EINVAL, "format requires blocks or size");
    }

    int async_mount = 0;
    pex_json_bool(params, "async", &async_mount);

    uint32_t nmax = fmt ? 64u : 0u;
    parse_u32_tok(params, "name_max", &nmax);
    if (nmax > 255u) {
        return reply_msg(reply, cap, PEX_EINVAL, "name_max must be <= 255");
    }

    swd_lfs_unmount();
    s_tlfs.mount_err = 0;
    s_tlfs.mount_steps = 0;
#ifdef CONFIG_SWD_FLASHER_STUB
    if (stub_can_use()) {
        int rc = stub_mount_begin(off, blk_sz, blocks, nmax, fmt);
        if (rc < 0) { return reply_msg(reply, cap, rc, "lfs stub init failed"); }
        if (async_mount) {
            uint32_t gen = ++s_tlfs.mount_gen;
            s_tlfs.mount_tid = pex_sched_post(on_mount_step, (void *)(uintptr_t)gen);
            return build_status_json(reply, cap);
        }
        while ((rc = stub_mount_step()) > 0) {}
        if (rc < 0) { return reply_msg(reply, cap, rc, fmt ? "lfs format failed" : "lfs mount failed"); }
        return build_status_json(reply, cap);
    }
#endif
    int rc = alloc_bufs(blk_sz);
    if (rc < 0) { return reply_msg(reply, cap, rc, "no PEX memory for lfs2 buffers"); }

    s_tlfs.flash_off = off;
    s_tlfs.block_size = blk_sz;
    cfg_setup(blk_sz, blocks, nmax);

    int err;
    if (fmt) {
        err = lfs_format(&s_tlfs.lfs, &s_tlfs.cfg);
        ensure_xip();
        if (err < 0) {
            free_bufs();
            return reply_msg(reply, cap, map_lfs_err(err), "lfs format failed");
        }
    } else if (s_tlfs.tgt && s_tlfs.tgt->flash_prep && s_tlfs.tgt->flash_finish) {
        /* Guarantee XIP is enabled before mounting without wasting ~150ms if already mapped. */
        uint32_t probe_w = 0;
        if (adiv5_mem_read32(s_tlfs.dap, s_tlfs.tinfo->flash_base + off, &probe_w) < 0 || probe_w == 0u) {
            if (s_tlfs.tgt->flash_prep(s_tlfs.dap, s_tlfs.tinfo) >= 0) {
                s_tlfs.tgt->flash_finish(s_tlfs.dap, s_tlfs.tinfo);
            }
        }
    }

#ifdef LFS_COOPERATIVE_MOUNT
    if (!fmt && async_mount) {
        err = lfs_mount_begin(&s_tlfs.lfs, &s_tlfs.cfg, &s_tlfs.mnt_cur);
        if (err < 0) {
            free_bufs();
            return reply_msg(reply, cap, map_lfs_err(err), "lfs mount failed");
        }
        s_tlfs.mounting = 1;
        s_tlfs.mount_err = 0;
        s_async_blocks_hint = blocks;
        s_async_nmax_hint = nmax;
        uint32_t gen = ++s_tlfs.mount_gen;
        s_tlfs.mount_tid = pex_sched_post(on_mount_step, (void *)(uintptr_t)gen);
        return build_status_json(reply, cap);
    }
#else
    (void)async_mount;
#endif

    err = lfs_mount(&s_tlfs.lfs, &s_tlfs.cfg);
    if (err < 0) {
        free_bufs();
        return reply_msg(reply, cap, map_lfs_err(err), "lfs mount failed");
    }

    finish_mount_ok(blocks, nmax);
    return build_status_json(reply, cap);
}

static int is_printable_ascii(const uint8_t *p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if ((c < 0x20u && c != '\n' && c != '\r' && c != '\t') || c > 0x7Eu) { return 0; }
    }
    return 1;
}

static int open_with_cfg(lfs_file_t *f, const char *path, int flags) {
    memset(&s_tlfs.file_cfg, 0, sizeof s_tlfs.file_cfg);
    s_tlfs.file_cfg.buffer = s_tlfs.file_buf;
    return lfs_file_opencfg(&s_tlfs.lfs, f, path, flags, &s_tlfs.file_cfg);
}

static int write_chunk_impl(const char *path, uint32_t off, int app, int fin,
                            const uint8_t *io, uint32_t n, uint32_t *written_out,
                            uint32_t *size_out, const char **err_msg) {
#ifdef CONFIG_SWD_FLASHER_STUB
    if (s_tlfs.stub_mode) {
        if (strlen(path) >= CM_LFS_PATH_MAX) {
            if (err_msg) { *err_msg = "path too long"; }
            return PEX_EINVAL;
        }
        int reopen = 1;
        if (s_tlfs.wr_open && !app && strcmp(s_tlfs.wr_path, path) == 0 && off > 0u) {
            reopen = 0;
        } else {
            close_stream_if_open();
        }
        uint32_t done = 0u;
        while (done < n || (done == 0u && n == 0u)) {
            uint32_t chunk = n - done;
            if (chunk > CM_LFS_BUF_SIZE) { chunk = CM_LFS_BUF_SIZE; }
            int is_first = (done == 0u && reopen);
            int is_last  = (fin && (done + chunk >= n));
            uint32_t flags = (is_first ? 1u : 0u) | (is_last ? 2u : 0u);
            memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
            pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
            s_tlfs.stub_mb.arg_off = off + done;
            s_tlfs.stub_mb.arg_len = chunk;
            s_tlfs.stub_mb.arg_flags = flags;
            if (chunk > 0u) { memcpy(s_tlfs.stub_mb.buf, io + done, chunk); }
            int rc = stub_rpc(CM_LFS_OP_WRITE, chunk);
            if (rc < 0) {
                s_tlfs.wr_open = 0;
                s_tlfs.wr_path[0] = 0;
                s_tlfs.wr_pos = 0;
                if (err_msg) { *err_msg = "stub write failed"; }
                return rc;
            }
            if (is_first && !is_last) {
                s_tlfs.wr_open = 1u;
                pex_snprintf(s_tlfs.wr_path, sizeof s_tlfs.wr_path, "%s", path);
            } else if (is_last) {
                s_tlfs.wr_open = 0u;
                s_tlfs.wr_path[0] = 0;
            }
            done += chunk;
            if (n == 0u) { break; }
        }
        s_tlfs.wr_pos = off + done;
        if (written_out) { *written_out = done; }
        if (size_out) { *size_out = s_tlfs.wr_pos; }
        return PEX_OK;
    }
#endif
    int reopen = 1;
    if (s_tlfs.wr_open && !app && strcmp(s_tlfs.wr_path, path) == 0 && off > 0) {
        reopen = 0;
    } else {
        close_stream_if_open();
    }

    int err = 0;
    if (reopen) {
        int flags = LFS_O_CREAT;
        if (app) { flags |= LFS_O_WRONLY | LFS_O_APPEND; }
        else if (off == 0) { flags |= LFS_O_WRONLY | LFS_O_TRUNC; }
        else { flags |= LFS_O_RDWR; }

        err = open_with_cfg(&s_tlfs.wr_file, path, flags);
        if (err == LFS_ERR_NOENT) {
            err = ensure_parent_dirs(path);
            if (err < 0) {
                if (err_msg) { *err_msg = "mkdir parent failed"; }
                return map_lfs_err(err);
            }
            err = open_with_cfg(&s_tlfs.wr_file, path, flags);
        }
        if (err < 0) {
            ensure_xip();
            if (err_msg) { *err_msg = "open failed"; }
            return map_lfs_err(err);
        }
        s_tlfs.wr_open = 1;
        pex_snprintf(s_tlfs.wr_path, sizeof s_tlfs.wr_path, "%s", path);
        s_tlfs.wr_pos = 0;
    }

    if (!app && off != s_tlfs.wr_pos) {
        if (lfs_file_seek(&s_tlfs.lfs, &s_tlfs.wr_file, (lfs_soff_t)off, LFS_SEEK_SET) < 0) {
            close_stream_if_open();
            ensure_xip();
            if (err_msg) { *err_msg = "seek failed"; }
            return PEX_EIO;
        }
        s_tlfs.wr_pos = off;
    }
    lfs_ssize_t wr = (n > 0) ? lfs_file_write(&s_tlfs.lfs, &s_tlfs.wr_file, io, (lfs_size_t)n) : 0;
    if (wr > 0) { s_tlfs.wr_pos += (uint32_t)wr; }
    if (wr < 0) {
        close_stream_if_open();
        ensure_xip();
        if (err_msg) { *err_msg = "write failed"; }
        return map_lfs_err((int)wr);
    }

    if (written_out) { *written_out = (uint32_t)wr; }
    if (fin) {
        lfs_soff_t sz = lfs_file_size(&s_tlfs.lfs, &s_tlfs.wr_file);
        int cerr = lfs_file_close(&s_tlfs.lfs, &s_tlfs.wr_file);
        s_tlfs.wr_open = 0;
        s_tlfs.wr_path[0] = 0;
        s_tlfs.wr_pos = 0;
        ensure_xip();
        if (cerr < 0) {
            if (err_msg) { *err_msg = "close failed"; }
            return map_lfs_err(cerr);
        }
        if (size_out) { *size_out = (uint32_t)(sz >= 0 ? sz : wr); }
    } else if (size_out) {
        *size_out = s_tlfs.wr_pos;
    }
    return PEX_OK;
}

static int prepare_xip_for_mount(uint32_t off) {
    if (s_tlfs.tgt && s_tlfs.tgt->flash_prep && s_tlfs.tgt->flash_finish) {
        uint32_t probe_w = 0;
        if (adiv5_mem_read32(s_tlfs.dap, s_tlfs.tinfo->flash_base + off, &probe_w) < 0 || probe_w == 0u) {
            if (s_tlfs.tgt->flash_prep(s_tlfs.dap, s_tlfs.tinfo) >= 0) {
                s_tlfs.tgt->flash_finish(s_tlfs.dap, s_tlfs.tinfo);
            }
        }
    }
    return PEX_OK;
}

int swd_lfs_job_mount_begin(uint32_t off, uint32_t blk_sz, uint32_t blocks, uint32_t nmax) {
#ifndef LFS_COOPERATIVE_MOUNT
    (void)off; (void)blk_sz; (void)blocks; (void)nmax;
    return PEX_ENOTSUP;
#else
    if (!s_tlfs.dap || !s_tlfs.dap->connected || !s_tlfs.tinfo) { return PEX_ESTATE; }
    if (s_tlfs.tinfo->flash_base && off >= s_tlfs.tinfo->flash_base) { off -= s_tlfs.tinfo->flash_base; }
    if (blk_sz == 0) { blk_sz = 4096u; }
    if (blk_sz < SWD_LFS_CACHE_SZ || (blk_sz % SWD_LFS_CACHE_SZ) != 0u || nmax > 255u) { return PEX_EINVAL; }

    swd_lfs_unmount();
    s_tlfs.mount_err = 0;
    s_tlfs.mount_steps = 0;
#ifdef CONFIG_SWD_FLASHER_STUB
    if (stub_can_use()) {
        return stub_mount_begin(off, blk_sz, blocks, nmax, 0);
    }
#endif
    int rc = alloc_bufs(blk_sz);
    if (rc < 0) { return rc; }

    s_tlfs.flash_off = off;
    s_tlfs.block_size = blk_sz;
    cfg_setup(blk_sz, blocks, nmax);
    prepare_xip_for_mount(off);

    int err = lfs_mount_begin(&s_tlfs.lfs, &s_tlfs.cfg, &s_tlfs.mnt_cur);
    if (err < 0) {
        free_bufs();
        return map_lfs_err(err);
    }
    s_tlfs.mounting = 1;
    s_async_blocks_hint = blocks;
    s_async_nmax_hint = nmax;
    return PEX_OK;
#endif
}

int swd_lfs_job_mount_step(void) {
#ifndef LFS_COOPERATIVE_MOUNT
    return PEX_ENOTSUP;
#else
    if (!s_tlfs.mounting) { return s_tlfs.mounted ? 0 : (s_tlfs.mount_err ? (int)s_tlfs.mount_err : PEX_ESTATE); }
#ifdef CONFIG_SWD_FLASHER_STUB
    if (s_tlfs.stub_mode) {
        return stub_mount_step();
    }
#endif
    int rc = lfs_mount_step(&s_tlfs.lfs, &s_tlfs.mnt_cur);
    s_tlfs.mount_steps++;
    if (rc > 0) { return 1; }
    s_tlfs.mounting = 0;
    if (rc < 0) {
        s_tlfs.mount_err = map_lfs_err(rc);
        free_bufs();
        return (int)s_tlfs.mount_err;
    }
    finish_mount_ok(s_async_blocks_hint, s_async_nmax_hint);
    return 0;
#endif
}

int swd_lfs_job_format(uint32_t off, uint32_t blk_sz, uint32_t blocks, uint32_t nmax) {
    if (!s_tlfs.dap || !s_tlfs.dap->connected || !s_tlfs.tinfo) { return PEX_ESTATE; }
    if (s_tlfs.tinfo->flash_base && off >= s_tlfs.tinfo->flash_base) { off -= s_tlfs.tinfo->flash_base; }
    if (blk_sz == 0) { blk_sz = 4096u; }
    if (blocks == 0 || blk_sz < SWD_LFS_CACHE_SZ || (blk_sz % SWD_LFS_CACHE_SZ) != 0u || nmax > 255u) {
        return PEX_EINVAL;
    }
    if (nmax == 0) { nmax = 64u; }

    swd_lfs_unmount();
#ifdef CONFIG_SWD_FLASHER_STUB
    if (stub_can_use()) {
        int rc = stub_mount_begin(off, blk_sz, blocks, nmax, 1);
        if (rc < 0) { return rc; }
        while ((rc = stub_mount_step()) > 0) {}
        return rc;
    }
#endif
    int rc = alloc_bufs(blk_sz);
    if (rc < 0) { return rc; }
    s_tlfs.flash_off = off;
    s_tlfs.block_size = blk_sz;
    cfg_setup(blk_sz, blocks, nmax);

    int err = lfs_format(&s_tlfs.lfs, &s_tlfs.cfg);
    ensure_xip();
    if (err < 0) { free_bufs(); return map_lfs_err(err); }
    err = lfs_mount(&s_tlfs.lfs, &s_tlfs.cfg);
    if (err < 0) { free_bufs(); return map_lfs_err(err); }
    finish_mount_ok(blocks, nmax);
    return PEX_OK;
}

int swd_lfs_job_poll(void) {
#ifdef CONFIG_SWD_FLASHER_STUB
    if (!s_tlfs.stub_mode || !s_tlfs.stub_busy) { return PEX_OK; }
    int rc = stub_rpc_poll();
    if (rc == PEX_EPENDING) { return PEX_EPENDING; }
    if (rc < 0) {
        if (s_tlfs.stub_pending_wr_open || s_tlfs.stub_pending_wr_close) {
            s_tlfs.wr_open = 0;
            s_tlfs.wr_path[0] = 0;
            s_tlfs.wr_pos = 0;
        }
    } else {
        if (s_tlfs.stub_pending_wr_open && !s_tlfs.stub_pending_wr_close) {
            s_tlfs.wr_open = 1u;
            pex_snprintf(s_tlfs.wr_path, sizeof s_tlfs.wr_path, "%s", s_tlfs.stub_mb.path);
        } else if (s_tlfs.stub_pending_wr_close) {
            s_tlfs.wr_open = 0u;
            s_tlfs.wr_path[0] = 0;
        }
    }
    s_tlfs.stub_pending_wr_open = 0u;
    s_tlfs.stub_pending_wr_close = 0u;
    return rc;
#else
    return PEX_OK;
#endif
}

int swd_lfs_job_mkdir(const char *path) {
    if (!s_tlfs.mounted) { return PEX_ESTATE; }
    close_stream_if_open();
#ifdef CONFIG_SWD_FLASHER_STUB
    if (s_tlfs.stub_mode) {
        memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
        pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
        s_tlfs.stub_pending_wr_open = 0u;
        s_tlfs.stub_pending_wr_close = 0u;
        return stub_rpc_start(CM_LFS_OP_MKDIR, 0u);
    }
#endif
    int err = ensure_parent_dirs(path);
    if (err == 0) {
        err = lfs_mkdir(&s_tlfs.lfs, path);
        if (err == LFS_ERR_EXIST) { err = 0; }
    }
    ensure_xip();
    return map_lfs_err(err);
}

int swd_lfs_job_rm(const char *path) {
    if (!s_tlfs.mounted) { return PEX_ESTATE; }
    close_stream_if_open();
#ifdef CONFIG_SWD_FLASHER_STUB
    if (s_tlfs.stub_mode) {
        memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
        pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
        s_tlfs.stub_pending_wr_open = 0u;
        s_tlfs.stub_pending_wr_close = 0u;
        return stub_rpc_start(CM_LFS_OP_RM, 0u);
    }
#endif
    int err = lfs_remove(&s_tlfs.lfs, path);
    ensure_xip();
    return map_lfs_err(err);
}

int swd_lfs_job_write_chunk(const char *path, uint32_t off, const uint8_t *data,
                            uint32_t len, int fin, uint32_t *size_out) {
    if (!s_tlfs.mounted) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_FLASHER_STUB
    if (s_tlfs.stub_mode) {
        if (strlen(path) >= CM_LFS_PATH_MAX || len > CM_LFS_BUF_SIZE) { return PEX_EINVAL; }
        int reopen = !(s_tlfs.wr_open && strcmp(s_tlfs.wr_path, path) == 0 && off > 0u);
        if (reopen) { close_stream_if_open(); }
        uint32_t flags = (reopen ? 1u : 0u) | (fin ? 2u : 0u);
        memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
        pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
        s_tlfs.stub_mb.arg_off = off;
        s_tlfs.stub_mb.arg_len = len;
        s_tlfs.stub_mb.arg_flags = flags;
        if (len > 0u) { memcpy(s_tlfs.stub_mb.buf, data, len); }
        s_tlfs.stub_pending_wr_open = (uint8_t)reopen;
        s_tlfs.stub_pending_wr_close = (uint8_t)(fin != 0);
        s_tlfs.wr_pos = off + len;
        if (size_out) { *size_out = s_tlfs.wr_pos; }
        return stub_rpc_start(CM_LFS_OP_WRITE, len);
    }
#endif
    return write_chunk_impl(path, off, 0, fin, data, len, NULL, size_out, NULL);
}

/* ---- WebSocket handler ---------------------------------------------------- */
int swd_lfs_op(const char *params, char *reply, size_t cap) {
    char act[16] = "status";
    pex_json_str(params, "action", act, sizeof act);

    if (strcmp(act, "status") == 0) {
        return build_status_json(reply, cap);
    }
    if (strcmp(act, "unmount") == 0) {
        swd_lfs_unmount();
        pex_snprintf(reply, cap, "{\"mounted\":false}");
        return (int)strlen(reply);
    }
    if (strcmp(act, "mount") == 0) {
        return mount_or_format(params, 0, reply, cap);
    }
    if (strcmp(act, "format") == 0) {
        return mount_or_format(params, 1, reply, cap);
    }

    if (s_tlfs.mounting) {
        return reply_msg(reply, cap, PEX_ESTATE, "mount in progress");
    }
    if (!s_tlfs.mounted) {
        return reply_msg(reply, cap, PEX_ESTATE, "lfs2 not mounted");
    }
    if (!s_tlfs.dap || !s_tlfs.dap->connected) {
        return reply_msg(reply, cap, PEX_ESTATE, "target not connected");
    }

    if (strcmp(act, "ls") == 0) {
        close_stream_if_open();
        char path[128] = "/";
        pex_json_str(params, "path", path, sizeof path);
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            if (strlen(path) >= CM_LFS_PATH_MAX) { return reply_msg(reply, cap, PEX_EINVAL, "path too long"); }
            pex_jw_t w;
            pex_jw_init(&w, reply, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "dir", path);
            pex_jw_arr(&w, "entries");
            uint32_t skip = 0u;
            for (;;) {
                memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
                pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
                s_tlfs.stub_mb.arg_off = skip;
                s_tlfs.stub_mb.arg_len = 0u;
                int rc = stub_rpc(CM_LFS_OP_LS, 0u);
                if (rc < 0) { return reply_msg(reply, cap, rc, "dir read failed"); }
                uint32_t bytes = s_tlfs.stub_mb.out_len;
                if (bytes > CM_LFS_BUF_SIZE) { bytes = CM_LFS_BUF_SIZE; }
                if (bytes > 0u) {
                    uint32_t nw = (bytes + 3u) / 4u;
                    rc = adiv5_mem_read_words(s_tlfs.dap,
                                              CM_LFS_MBOX_ADDR + (uint32_t)offsetof(cm_lfs_mbox_t, buf),
                                              (uint32_t *)s_tlfs.stub_mb.buf, nw);
                    if (rc < 0) { return reply_msg(reply, cap, rc, "dir buf read failed"); }
                }
                uint32_t pos = 0u, count = 0u;
                while (pos + 6u <= bytes) {
                    uint8_t etype = s_tlfs.stub_mb.buf[pos++];
                    uint8_t nl    = s_tlfs.stub_mb.buf[pos++];
                    uint32_t esz  = (uint32_t)s_tlfs.stub_mb.buf[pos] |
                                    ((uint32_t)s_tlfs.stub_mb.buf[pos + 1] << 8) |
                                    ((uint32_t)s_tlfs.stub_mb.buf[pos + 2] << 16) |
                                    ((uint32_t)s_tlfs.stub_mb.buf[pos + 3] << 24);
                    pos += 4u;
                    if (pos + nl > bytes) { break; }
                    char ename[256];
                    memcpy(ename, &s_tlfs.stub_mb.buf[pos], nl);
                    ename[nl] = 0;
                    pos += nl;
                    pex_jw_obj(&w, NULL);
                    pex_jw_str(&w, "name", ename);
                    pex_jw_bool(&w, "dir", etype == LFS_TYPE_DIR);
                    pex_jw_int(&w, "size", (int64_t)esz);
                    pex_jw_end(&w);
                    count++;
                }
                skip += count;
                if (skip >= s_tlfs.stub_mb.out_total || count == 0u) { break; }
            }
            pex_jw_end(&w);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
#endif
        lfs_dir_t d;
        int err = lfs_dir_open(&s_tlfs.lfs, &d, path);
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "dir open failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "dir", path);
        pex_jw_arr(&w, "entries");
        struct lfs_info info;
        while ((err = lfs_dir_read(&s_tlfs.lfs, &d, &info)) > 0) {
            if (strcmp(info.name, ".") == 0 || strcmp(info.name, "..") == 0) { continue; }
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "name", info.name);
            pex_jw_bool(&w, "dir", info.type == LFS_TYPE_DIR);
            pex_jw_int(&w, "size", (int64_t)info.size);
            pex_jw_end(&w);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        lfs_dir_close(&s_tlfs.lfs, &d);
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "dir read failed"); }
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "stat") == 0) {
        close_stream_if_open();
        char path[128];
        if (!pex_json_str(params, "path", path, sizeof path)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need path");
        }
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
            pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
            int rc = stub_rpc(CM_LFS_OP_STAT, 0u);
            if (rc < 0) { return reply_msg(reply, cap, rc, "stat failed"); }
            pex_jw_t w;
            pex_jw_init(&w, reply, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "path", path);
            pex_jw_str(&w, "type", s_tlfs.stub_mb.out_type == LFS_TYPE_DIR ? "dir" : "file");
            pex_jw_int(&w, "size", (int64_t)s_tlfs.stub_mb.out_len);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
#endif
        struct lfs_info info;
        int err = lfs_stat(&s_tlfs.lfs, path, &info);
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "stat failed"); }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "path", path);
        pex_jw_str(&w, "type", info.type == LFS_TYPE_DIR ? "dir" : "file");
        pex_jw_int(&w, "size", (int64_t)info.size);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "mkdir") == 0) {
        close_stream_if_open();
        char path[128];
        if (!pex_json_str(params, "path", path, sizeof path)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need path");
        }
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
            pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
            int rc = stub_rpc(CM_LFS_OP_MKDIR, 0u);
            if (rc < 0) { return reply_msg(reply, cap, rc, "mkdir failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true}");
            return (int)strlen(reply);
        }
#endif
        int err = ensure_parent_dirs(path);
        if (err == 0) {
            err = lfs_mkdir(&s_tlfs.lfs, path);
            if (err == LFS_ERR_EXIST) { err = 0; }
        }
        ensure_xip();
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "mkdir failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "rm") == 0) {
        close_stream_if_open();
        char path[128];
        if (!pex_json_str(params, "path", path, sizeof path)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need path");
        }
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
            pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
            int rc = stub_rpc(CM_LFS_OP_RM, 0u);
            if (rc < 0) { return reply_msg(reply, cap, rc, "rm failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true}");
            return (int)strlen(reply);
        }
#endif
        int err = lfs_remove(&s_tlfs.lfs, path);
        ensure_xip();
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "rm failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true}");
        return (int)strlen(reply);
    }

    if (strcmp(act, "read") == 0) {
        close_stream_if_open();
        char path[128];
        if (!pex_json_str(params, "path", path, sizeof path)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need path");
        }
        uint32_t off = 0, want = SWD_LFS_IO_SZ;
        parse_u32_tok(params, "offset", &off);
        parse_u32_tok(params, "len", &want);
        if (want == 0 || want > SWD_LFS_IO_SZ) {
            return reply_msg(reply, cap, PEX_EINVAL, "len must be 1..512");
        }

#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            static uint8_t io[SWD_LFS_IO_SZ + 1u];
            memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
            pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", path);
            int rc = stub_rpc(CM_LFS_OP_STAT, 0u);
            if (rc < 0) { return reply_msg(reply, cap, rc, "open failed"); }
            uint32_t total_sz = s_tlfs.stub_mb.out_len;
            s_tlfs.stub_mb.arg_off = off;
            s_tlfs.stub_mb.arg_len = want;
            rc = stub_rpc(CM_LFS_OP_READ, 0u);
            if (rc < 0) { return reply_msg(reply, cap, rc, "read failed"); }
            uint32_t n = s_tlfs.stub_mb.out_len;
            if (n > want) { n = want; }
            if (n > 0u) {
                rc = adiv5_mem_read(s_tlfs.dap,
                                    CM_LFS_MBOX_ADDR + (uint32_t)offsetof(cm_lfs_mbox_t, buf),
                                    io, n);
                if (rc < 0) { return reply_msg(reply, cap, rc, "read failed"); }
            }
            pex_jw_t w;
            pex_jw_init(&w, reply, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_hex(&w, "hex", io, (size_t)n);
            if (n > 0 && is_printable_ascii(io, n)) {
                io[n] = 0;
                pex_jw_str(&w, "text", (const char *)io);
            }
            pex_jw_int(&w, "bytes", (int64_t)n);
            pex_jw_int(&w, "offset", (int64_t)off);
            pex_jw_int(&w, "size", (int64_t)total_sz);
            pex_jw_bool(&w, "eof", (off + n) >= total_sz);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
#endif
        lfs_file_t f;
        int err = open_with_cfg(&f, path, LFS_O_RDONLY);
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "open failed"); }
        lfs_soff_t total = lfs_file_size(&s_tlfs.lfs, &f);
        if (off > 0 && lfs_file_seek(&s_tlfs.lfs, &f, (lfs_soff_t)off, LFS_SEEK_SET) < 0) {
            lfs_file_close(&s_tlfs.lfs, &f);
            return reply_msg(reply, cap, PEX_EIO, "seek failed");
        }
        static uint8_t io[SWD_LFS_IO_SZ + 1u];
        lfs_ssize_t n = lfs_file_read(&s_tlfs.lfs, &f, io, want);
        lfs_file_close(&s_tlfs.lfs, &f);
        if (n < 0) { return reply_msg(reply, cap, map_lfs_err((int)n), "read failed"); }

        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_hex(&w, "hex", io, (size_t)n);
        if (n > 0 && is_printable_ascii(io, (uint32_t)n)) {
            io[n] = 0;
            pex_jw_str(&w, "text", (const char *)io);
        }
        pex_jw_int(&w, "bytes", (int64_t)n);
        pex_jw_int(&w, "offset", (int64_t)off);
        pex_jw_int(&w, "size", (int64_t)(total >= 0 ? total : n));
        pex_jw_bool(&w, "eof", total < 0 || (uint32_t)(off + (uint32_t)n) >= (uint32_t)total);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    if (strcmp(act, "write") == 0) {
        char path[128];
        if (!pex_json_str(params, "path", path, sizeof path)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need path");
        }
        static uint8_t io[SWD_LFS_IO_SZ];
        static char hex[SWD_LFS_IO_SZ * 2u + 1u];
        static char txt[SWD_LFS_IO_SZ + 1u];
        int n = -1;
        if (pex_json_str(params, "hex", hex, sizeof hex)) {
            n = hex_decode_buf(hex, io, sizeof io);
            if (n < 0) { return reply_msg(reply, cap, PEX_EINVAL, "bad hex"); }
        } else if (pex_json_str(params, "data", txt, sizeof txt)) {
            n = (int)strlen(txt);
            memcpy(io, txt, (size_t)n);
        } else {
            return reply_msg(reply, cap, PEX_EINVAL, "need data or hex");
        }

        uint32_t off = 0;
        int app = 0, fin = 1;
        parse_u32_tok(params, "offset", &off);
        pex_json_bool(params, "append", &app);
        pex_json_bool(params, "final", &fin);

        uint32_t wr_bytes = 0, total_sz = 0;
        const char *emsg = "write failed";
        int wrc = write_chunk_impl(path, off, app, fin, io, (uint32_t)n, &wr_bytes, &total_sz, &emsg);
        if (wrc < 0) { return reply_msg(reply, cap, wrc, emsg); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"written\":%u,\"size\":%u}",
                     (unsigned)wr_bytes, (unsigned)total_sz);
        return (int)strlen(reply);
    }

    if (strcmp(act, "push") == 0) {
        close_stream_if_open();
        char src[128], dst[128];
        if (!pex_json_str(params, "src", src, sizeof src) ||
            !pex_json_str(params, "dst", dst, sizeof dst)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need src and dst");
        }
        int hfd = pex_fs_open(src, PEX_FS_READ, NULL, NULL);
        if (hfd < 0) { return reply_msg(reply, cap, hfd, "host open failed"); }
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            uint32_t total = 0u;
            int rc = PEX_OK;
            for (;;) {
                int r = pex_fs_read(hfd, s_tlfs.stub_mb.buf, CM_LFS_BUF_SIZE, NULL, NULL);
                if (r < 0) { rc = r; break; }
                memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
                pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", dst);
                s_tlfs.stub_mb.arg_off = total;
                s_tlfs.stub_mb.arg_len = (uint32_t)r;
                s_tlfs.stub_mb.arg_flags = (total == 0u ? 1u : 0u) | (r == 0 ? 2u : 0u);
                rc = stub_rpc(CM_LFS_OP_WRITE, (uint32_t)r);
                if (rc < 0) { break; }
                total += (uint32_t)r;
                if (r == 0) { break; }
            }
            pex_fs_close(hfd);
            if (rc < 0) { return reply_msg(reply, cap, rc, "push failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true,\"bytes\":%u}", (unsigned)total);
            return (int)strlen(reply);
        }
#endif
        int err = ensure_parent_dirs(dst);
        if (err < 0) {
            pex_fs_close(hfd);
            return reply_msg(reply, cap, map_lfs_err(err), "mkdir parent failed");
        }
        lfs_file_t tf;
        err = open_with_cfg(&tf, dst, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
        if (err < 0) {
            pex_fs_close(hfd);
            ensure_xip();
            return reply_msg(reply, cap, map_lfs_err(err), "target open failed");
        }
        static uint8_t io[SWD_LFS_IO_SZ];
        uint32_t total = 0;
        for (;;) {
            int r = pex_fs_read(hfd, io, sizeof io, NULL, NULL);
            if (r < 0) { err = r; break; }
            if (r == 0) { err = 0; break; }
            lfs_ssize_t wr = lfs_file_write(&s_tlfs.lfs, &tf, io, (lfs_size_t)r);
            if (wr < 0) { err = map_lfs_err((int)wr); break; }
            total += (uint32_t)wr;
        }
        int cerr = lfs_file_close(&s_tlfs.lfs, &tf);
        pex_fs_close(hfd);
        ensure_xip();
        if (err < 0 || cerr < 0) {
            return reply_msg(reply, cap, err < 0 ? err : map_lfs_err(cerr), "push failed");
        }
        pex_snprintf(reply, cap, "{\"ok\":true,\"bytes\":%u}", (unsigned)total);
        return (int)strlen(reply);
    }

    if (strcmp(act, "pull") == 0) {
        close_stream_if_open();
        char src[128], dst[128];
        if (!pex_json_str(params, "src", src, sizeof src) ||
            !pex_json_str(params, "dst", dst, sizeof dst)) {
            return reply_msg(reply, cap, PEX_EINVAL, "need src and dst");
        }
#ifdef CONFIG_SWD_FLASHER_STUB
        if (s_tlfs.stub_mode) {
            memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
            pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", src);
            int rc = stub_rpc(CM_LFS_OP_STAT, 0u);
            if (rc < 0) { return reply_msg(reply, cap, rc, "target open failed"); }
            int hfd = pex_fs_open(dst, PEX_FS_WRITE, NULL, NULL);
            if (hfd < 0) { return reply_msg(reply, cap, hfd, "host open failed"); }
            uint32_t total = 0u;
            for (;;) {
                memset(s_tlfs.stub_mb.path, 0, sizeof s_tlfs.stub_mb.path);
                pex_snprintf(s_tlfs.stub_mb.path, sizeof s_tlfs.stub_mb.path, "%s", src);
                s_tlfs.stub_mb.arg_off = total;
                s_tlfs.stub_mb.arg_len = CM_LFS_BUF_SIZE;
                rc = stub_rpc(CM_LFS_OP_READ, 0u);
                if (rc < 0) { break; }
                uint32_t r = s_tlfs.stub_mb.out_len;
                if (r == 0u) { break; }
                if (r > CM_LFS_BUF_SIZE) { r = CM_LFS_BUF_SIZE; }
                rc = adiv5_mem_read(s_tlfs.dap,
                                    CM_LFS_MBOX_ADDR + (uint32_t)offsetof(cm_lfs_mbox_t, buf),
                                    s_tlfs.stub_mb.buf, r);
                if (rc < 0) { break; }
                int wr = pex_fs_write(hfd, s_tlfs.stub_mb.buf, r, NULL, NULL);
                if (wr < 0) { rc = wr; break; }
                total += r;
                if (r < CM_LFS_BUF_SIZE) { break; }
            }
            pex_fs_close(hfd);
            if (rc < 0) { return reply_msg(reply, cap, rc, "pull failed"); }
            pex_snprintf(reply, cap, "{\"ok\":true,\"bytes\":%u}", (unsigned)total);
            return (int)strlen(reply);
        }
#endif
        lfs_file_t tf;
        int err = open_with_cfg(&tf, src, LFS_O_RDONLY);
        if (err < 0) { return reply_msg(reply, cap, map_lfs_err(err), "target open failed"); }
        int hfd = pex_fs_open(dst, PEX_FS_WRITE, NULL, NULL);
        if (hfd < 0) {
            lfs_file_close(&s_tlfs.lfs, &tf);
            return reply_msg(reply, cap, hfd, "host open failed");
        }
        static uint8_t io[SWD_LFS_IO_SZ];
        uint32_t total = 0;
        int rc = PEX_OK;
        for (;;) {
            lfs_ssize_t r = lfs_file_read(&s_tlfs.lfs, &tf, io, sizeof io);
            if (r < 0) { rc = map_lfs_err((int)r); break; }
            if (r == 0) { break; }
            int wr = pex_fs_write(hfd, io, (size_t)r, NULL, NULL);
            if (wr < 0) { rc = wr; break; }
            total += (uint32_t)r;
        }
        pex_fs_close(hfd);
        lfs_file_close(&s_tlfs.lfs, &tf);
        if (rc < 0) { return reply_msg(reply, cap, rc, "pull failed"); }
        pex_snprintf(reply, cap, "{\"ok\":true,\"bytes\":%u}", (unsigned)total);
        return (int)strlen(reply);
    }

    return reply_msg(reply, cap, PEX_EINVAL, "unknown action");
}

#endif /* CONFIG_SWD_TARGET_LFS */
