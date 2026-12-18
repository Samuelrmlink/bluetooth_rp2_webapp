#ifndef SWD_TAR_H
#define SWD_TAR_H

#include <stddef.h>
#include <stdint.h>

#define SWD_TAR_MAX_ENTRIES 16

typedef struct {
    char     name[64];
    uint32_t data_off;
    uint32_t size;
} swd_tar_entry_t;

typedef struct {
    int             fd;
    uint32_t        file_size;
    uint32_t        scan_off;
    int             n_entries;
    swd_tar_entry_t entries[SWD_TAR_MAX_ENTRIES];
    /* Streaming step iterator inside manifest.json */
    uint32_t        manifest_off;
    uint32_t        manifest_size;
    uint32_t        steps_cur_off;  /* current byte offset in file of next '{' in "steps":[...] */
    uint32_t        steps_end_off;  /* file offset of closing ']' */
    int             steps_done;
} swd_tar_t;

/* Synchronous helper on lfs:/ or async-pumped via callback on sd:/ */
typedef void (*swd_tar_cb)(void *arg, int rc);

void swd_tar_init(swd_tar_t *t);
void swd_tar_close(swd_tar_t *t);

/* Index ustar headers without extracting files. Calls cb(arg, PEX_OK or PEX_E*). */
void swd_tar_index_start(swd_tar_t *t, int fd, uint32_t file_size, swd_tar_cb cb, void *arg);

const swd_tar_entry_t *swd_tar_find(const swd_tar_t *t, const char *name);

/* Prepare O(1)-RAM step iterator over "steps": [ {...}, ... ] in manifest. */
void swd_tar_steps_begin(swd_tar_t *t, const swd_tar_entry_t *manifest, swd_tar_cb cb, void *arg);

/* Read next step JSON object '{...}' into out_buf[0..cap).
 * Callback rc: >0 length of step object, 0 = end of steps, <0 = PEX_E*. */
void swd_tar_next_step(swd_tar_t *t, char *out_buf, size_t cap, swd_tar_cb cb, void *arg);

/* Read exactly n bytes (or up to EOF) from file offset, supporting lfs:/ and sd:/. */
void swd_fs_pread(int fd, uint32_t off, void *dst, uint32_t n, swd_tar_cb cb, void *arg);

#endif
