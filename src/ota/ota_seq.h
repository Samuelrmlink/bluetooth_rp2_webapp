/*
 * Non-blocking sequenced OTA runner for SD card files, LittleFS files,
 * BTGB multi-image bundles, and post-confirmation co-processor handoff.
 */
#ifndef OTA_SEQ_H
#define OTA_SEQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OTA_SEQ_MAX_STEPS 6
#define OTA_SEQ_PATH_MAX  80

typedef enum {
    OTA_STEP_IMAGE = 1,    /* stream full/delta/mcuboot/BTGB into img_mgmt_stream_* */
    OTA_STEP_COPROC = 2,   /* stage co-processor binary to fw/c6/pending|update.bin(.z) */
    OTA_STEP_LFS_FILE = 3, /* copy SD/LFS file atomically to lfs:<dst> */
} ota_step_kind_t;

typedef struct {
    ota_step_kind_t kind;
    char src[OTA_SEQ_PATH_MAX]; /* "sd:/..." or "lfs:/..." (or bare lfs path) */
    char dst[64];               /* target lfs path for LFS_FILE / optional override for COPROC */
} ota_seq_step_t;

typedef struct {
    ota_seq_step_t steps[OTA_SEQ_MAX_STEPS];
    uint8_t count;
    bool arm;     /* arm inactive RP2350 slot if a host image was programmed (default true) */
    bool reboot;  /* schedule deferred reboot after sequence completes (default false) */
} ota_seq_plan_t;

/* Start executing a plan (or a single file path, including .json manifest on SD/LFS,
 * or an inline JSON object with {"steps":[...],"arm":true,"reboot":false}).
 * Returns 0 on start or negative errno; err_buf receives a human message on error. */
int  ota_seq_start_plan(const ota_seq_plan_t *plan, char *err_buf, size_t err_cap);
int  ota_seq_start_path(const char *path, bool arm, bool reboot, char *err_buf, size_t err_cap);
int  ota_seq_start_json(const char *json, bool def_arm, bool def_reboot, char *err_buf, size_t err_cap);

/* Abort an active sequence cleanly (closes SD/LFS handles & removes .tmp files). */
void ota_seq_abort(void);

/* Cooperative main-loop step (called from smp_os_tick). */
void ota_seq_poll(uint32_t now_ms);

/* True while a sequence is streaming or staging. */
bool ota_seq_active(void);

/* True when a deferred co-processor image (fw/c6/pending.bin[.z]) is waiting for
 * RP2350 confirmation (ota.confirm / MCUmgr image confirm). */
bool ota_seq_coproc_pending(void);

/* Remove any deferred co-processor image (fw/c6/pending.bin[.z]) when a TBYB
 * RP2350 boot is reverted or aborted so it cannot trigger on a future boot. */
void ota_seq_discard_pending(void);

/* Render current sequencer status as a JSON object into dst. */
size_t ota_seq_status_json(char *dst, size_t cap);

#endif
