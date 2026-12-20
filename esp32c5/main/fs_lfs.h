/* LittleFS on the "littlefs" partition. Geometry matches the RP2350 volume
 * (256-byte read/prog, 4 KB blocks, 32-byte lookahead, 500 block cycles) so
 * cfg/wifi.json written by either target is the same file. */
#ifndef C5_FS_LFS_H
#define C5_FS_LFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int fs_mount(void);
bool fs_mounted(void);
void fs_lock(void);
void fs_unlock(void);

int fs_usage(uint32_t *used, uint32_t *total, uint32_t *block_size, uint32_t *blocks, uint32_t *used_blocks);

bool fs_stat(const char *path, size_t *size);
bool fs_is_dir(const char *path);
int fs_read_file(const char *path, void *dst, size_t cap, size_t *got);
int fs_write_file(const char *path, const void *src, size_t n);
int fs_mkdir_p(const char *path);
int fs_delete(const char *path);
int fs_rename(const char *from, const char *to);
int fs_replace(const char *from, const char *to);
int fs_list_json(const char *dir, char *buf, size_t cap);

typedef void (*fs_walk_fn)(const char *name, bool is_dir, size_t size, void *ctx);
int fs_list_dir(const char *dir, fs_walk_fn cb, void *ctx);

/* Thread-safe multi-handle LittleFS file API (returns 0 / bytes on success,
 * or negative LittleFS error code LFS_ERR_*). */
#define FS_O_READ   0
#define FS_O_WRITE  1
#define FS_O_APPEND 2
#define FS_O_UPDATE 3

typedef struct fs_file fs_file_t;
int fs_file_open(const char *path, int mode, fs_file_t **out);
int fs_file_read(fs_file_t *f, void *buf, size_t n);
int fs_file_write(fs_file_t *f, const void *buf, size_t n);
int fs_file_seek(fs_file_t *f, uint32_t pos);
int32_t fs_file_size(fs_file_t *f);
int fs_file_close(fs_file_t *f);

/* Open for a streaming read. The caller locks around each pread. */
typedef struct fs_rd fs_rd_t;
fs_rd_t *fs_open_read(const char *path, uint32_t *size);
int fs_pread(fs_rd_t *f, uint32_t off, void *dst, uint32_t n);
void fs_close_read(fs_rd_t *f);

/* Streaming write. Parent directories are created. */
typedef struct fs_wr fs_wr_t;
fs_wr_t *fs_open_write(const char *path);
int fs_pwrite(fs_wr_t *f, const void *src, uint32_t n);
int fs_close_write(fs_wr_t *f, bool abort);

/* Write n bytes at off. trunc is only for offset 0 of a new websocket
 * upload (RDWR|CREAT, TRUNC when trunc). Returns n, or a negative lfs error. */
int fs_write_at(const char *path, uint32_t off, const void *src, uint32_t n, int trunc, uint32_t *size_out);

/* Watch hook invoked after LittleFS mutations ("write", "delete", "rename")
 * with fs_lock() released. */
typedef void (*fs_watch_fn)(const char *path, const char *op);
void fs_on_watch(fs_watch_fn fn);

#endif
