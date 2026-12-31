#ifndef BTGW_FS_UNTAR_H
#define BTGW_FS_UNTAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Streaming POSIX ustar archive parser with zero OS / lwIP / IDF dependencies.
 * Feeds arbitrary chunk sizes (down to 1 byte) and invokes callbacks for each
 * regular file. Safe to abort mid-stream without leaking open file handles. */

#define FS_UNTAR_PATH_MAX      128u
#define FS_UNTAR_MAX_FILE_SIZE (4u * 1024u * 1024u)

typedef int (*fs_untar_begin_fn)(void *ctx, const char *path, uint32_t size);
typedef int (*fs_untar_write_fn)(void *ctx, const uint8_t *data, size_t len);
typedef int (*fs_untar_end_fn)(void *ctx, const char *path, bool ok);

typedef struct {
    uint8_t  hdr[512];
    uint16_t hdr_len;
    uint8_t  state;
    uint8_t  zero_blocks;
    bool     file_open;
    uint32_t data_left;
    uint32_t pad_left;
    uint32_t files_written;
    uint32_t bytes_written;
    int      last_cb_err;
    char     path[FS_UNTAR_PATH_MAX + 1];
    char     err[64];
    fs_untar_begin_fn begin_cb;
    fs_untar_write_fn write_cb;
    fs_untar_end_fn   end_cb;
    void             *ctx;
} fs_untar_t;

void fs_untar_init(fs_untar_t *u,
                   fs_untar_begin_fn begin_cb,
                   fs_untar_write_fn write_cb,
                   fs_untar_end_fn end_cb,
                   void *ctx);

/* Set an error message (e.g. from a callback before returning < 0). */
void fs_untar_set_err(fs_untar_t *u, const char *msg);

/* Feed arbitrary incoming bytes. Returns 0 on success, -1 on error (with u->err
 * populated and any in-flight file aborted via end_cb(ctx, path, false)). */
int fs_untar_feed(fs_untar_t *u, const uint8_t *data, size_t len);

/* Verify the archive reached clean EOF (two consecutive all-zero 512-byte
 * blocks). On truncation or prior error, aborts any open file and returns -1. */
int fs_untar_finish(fs_untar_t *u);

/* Abort an in-flight stream cleanly. Safe to call multiple times; if a file is
 * currently open, invokes end_cb(ctx, path, false) once. */
void fs_untar_abort(fs_untar_t *u);

#endif
