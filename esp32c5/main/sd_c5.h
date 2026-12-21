#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SD_C5_MOUNT_POINT "/sd"

bool sd_c5_init(void);
bool sd_c5_remount(void);
void sd_c5_unmount(void);

bool sd_c5_mounted(void);
const char *sd_c5_state(void);
bool sd_c5_usage(uint64_t *used_bytes, uint64_t *total_bytes);
int  sd_c5_status_json(char *dst, size_t cap);

/* Async format & speed bench (FreeRTOS worker tasks, emitting sd.progress / sd.state). */
bool sd_c5_format_start(const char *fs, uint32_t cluster, char *err, size_t err_cap);
bool sd_c5_bench_start(uint32_t mb, char *err, size_t err_cap);

/* Maps relative path (no leading slash, no "..") into "/sd" or "/sd/<rel>". */
bool sd_c5_vfs_path(const char *rel, char *out, size_t cap);
