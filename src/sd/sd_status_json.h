/*
 * Platform-neutral SD card status JSON formatter & FAT32/exFAT geometry math.
 * Shared between RP2350 (src/sd/sd_api.c, sd_ops.c) and ESP32 (esp32c5/main/sd_c5.c)
 * as well as host unit tests (no FatFs, lwIP, or SDK headers).
 */
#ifndef BTGW_SD_STATUS_JSON_H
#define BTGW_SD_STATUS_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    SD_FMT_NONE  = 0,
    SD_FMT_FAT32 = 1,
    SD_FMT_EXFAT = 2,
};

enum {
    SD_OP_STATE_IDLE    = 0,
    SD_OP_STATE_RUNNING = 1,
    SD_OP_STATE_DONE    = 2,
    SD_OP_STATE_ERROR   = 3,
};

typedef struct {
    bool        present;
    bool        mounted;
    const char *state;      /* "ok", "none", "settling", "error", "formatting" */
    const char *fs;         /* "fat32", "exfat", ..., "-" */
    uint64_t    total_bytes;
    uint64_t    free_bytes;
    const char *error;      /* optional top-level error (emitted when non-empty) */

    struct {
        const char *type;       /* "sdio", "spi", "-" */
        const char *configured; /* saved bus mode when dual-bus build, else NULL */
        bool        dual;       /* true when runtime SDIO/SPI switching is supported */
        uint8_t     width;
        uint32_t    clock_khz;
        bool        crc;
    } bus;

    bool has_geom;
    struct {
        uint32_t sector_bytes;
        uint32_t sectors_per_cluster;
        uint32_t cluster_bytes;
        uint32_t clusters;
        uint32_t fat_sectors;
        uint8_t  n_fats;
    } geom;

    bool has_card;
    struct {
        uint64_t bytes;
        bool     sdhc;
        bool     cid_ok;
        uint8_t  mid;
        char     oem[3];
        char     name[6];
        uint8_t  rev_major;
        uint8_t  rev_minor;
        uint32_t serial;
        uint16_t year;
        uint8_t  month;
    } card;

    struct {
        bool        available;
        int         state;  /* SD_OP_STATE_* */
        const char *phase;
        uint32_t    done;
        uint32_t    total;
        int         fs;     /* SD_FMT_* */
        uint32_t    cluster;
        const char *error;
    } format;

    struct {
        int         state;  /* SD_OP_STATE_* */
        uint32_t    mb;
        uint32_t    chunk;
        uint32_t    done_kb;
        uint32_t    write_kbps;
        uint32_t    read_kbps;
        uint32_t    busy_max_us;
        const char *error;
    } bench;

    bool has_pins;
    struct {
        int sck, mosi, miso, cs, cd, freq_khz;
    } pins;

    /* Optional raw JSON suffix fields starting with ',' (e.g. RP2350 "worker"). */
    const char *extra_json;
} sd_status_info_t;

/* Shared FAT32/exFAT formatting geometry rules (SD Association defaults). */
int         sd_fmt_default_fs(uint64_t bytes);
uint32_t    sd_fmt_default_cluster(int fs, uint64_t bytes);
uint32_t    sd_fmt_default_align(uint64_t bytes);
bool        sd_fmt_cluster_ok(int fs, uint32_t cluster, uint64_t bytes, const char **err);
uint32_t    sd_fmt_est_sectors(int fs, uint32_t cluster, uint64_t bytes);
const char *sd_fmt_fs_name(int fs);
const char *sd_fmt_state_name(int state);

/* Format just the "format","card","defaults","options" members (no braces).
 * Returns written length or -1 on truncation. */
int sd_format_part_fmt_json(char *dst, size_t cap, const sd_status_info_t *st);

/* Format the full GET /api/sd & sd.status JSON object.
 * Returns written length or -1 on truncation. */
int sd_status_fmt_json(char *dst, size_t cap, const sd_status_info_t *st);

/* Format the lightweight sd.state push event JSON object.
 * Returns written length or -1 on truncation. */
int sd_state_fmt_json(char *dst, size_t cap, const sd_status_info_t *st);

#endif
