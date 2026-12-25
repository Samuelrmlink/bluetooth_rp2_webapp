/*
 * The storage worker's loop: card presence and mounting, then whatever the
 * HTTP side posted (transfer slots in OPENING, a format), then idle. The
 * km003c logger did the media part (logw_tick, media_error); without a
 * logger it lives here.
 */
#include "sd/sd_core.h"

#include "autoconf.h"
#include "fs/fs_watch.h"
#include "sd/sd_api.h"
#include "sd/sd_card.h"
#if CONFIG_SD_CRASHLOG
#include "sd/sd_crash.h"
#endif
#include "sd/sd_jobs.h"
#include "sd/sd_port.h"
#include "sd/sd_store.h"
#include "sd/sd_worker.h"

#define MEDIA_RETRY_US 500000u      /* try to mount again this often */
#define FREE_REFRESH_US 5000000u    /* free space, now and then (FAT scan) */

static struct sd_pub pub = { .fs = "-" };
static uint64_t next_mount_us, next_free_us;
static volatile bool remount_req;

const struct sd_pub *sd_pub(void) { return &pub; }

void sd_core_request_remount(void) {
    remount_req = true;
    sdw_kick();
}

static void publish_free(void) {
    uint64_t fr = 0, tot = 0;
    if (ls_statfs(&fr, &tot) == LS_OK) {
        pub.free_bytes = fr;
        pub.total_bytes = tot;
    }
}

void sd_core_media_tick(void) {
    sdw_set_phase("media");                          /* detect, mount, free space */
    uint64_t now = sd_port_now_us();
    pub.present = ls_present();
    if (ls_media() == LS_MEDIA_OK) {
        if (!pub.present) {                          /* pulled */
            ls_unmount();
            pub.errors++;
        } else if (now >= next_free_us) {
            publish_free();
            next_free_us = now + FREE_REFRESH_US;
        }
    } else if (now >= next_mount_us) {
        int r = ls_mount();
        next_mount_us = now + MEDIA_RETRY_US;
        if (r == LS_OK) {
            publish_free();
            next_free_us = now + FREE_REFRESH_US;
        } else if (r != LS_ENOMEDIA && r != LS_EBUSY) {
            pub.errors++;
        }
    }
    pub.media = ls_media();
    pub.fs = ls_fs_name();
    if (pub.media == LS_MEDIA_OK) {
        ls_fs_geom(&pub.geom);
    } else {
        pub.free_bytes = pub.total_bytes = 0;
        pub.geom.valid = false;
    }
}

void sd_core_release_card(void) {
    pub.formatting = true;
    ls_unmount();
    pub.media = ls_media();
    pub.fs = ls_fs_name();
    pub.geom.valid = false;
    next_mount_us = 0;
}

void sd_core_worker_body(void) {
    for (;;) {
        if (remount_req) {
            remount_req = false;
            ls_unmount();
            pub.media = ls_media();
            pub.fs = ls_fs_name();
            pub.geom.valid = false;
            next_mount_us = 0;
            next_free_us = 0;
        }
        sd_core_media_tick();
        if (sd_format_running()) {
            sdw_set_phase("format");
            sd_format_run();
            pub.formatting = false;
            next_mount_us = 0;
            next_free_us = 0;
            continue;
        }
        bool worked = false;
        for (int x = 0; x < SD_XFERS; x++) {
            if (sd_xfer_state(x) == SDX_OPENING) {
                sd_xfer_run(x);
                worked = true;
                next_free_us = 0;                    /* a write may have changed it */
            }
        }
        /* The Lua file module's and the HTTP client's jobs, after the
         * transfers: a browser upload is not held up by a script. */
        if (sdj_run()) {
            worked = true;          /* free space: the 5 s refresh catches up */
        }
#if CONFIG_SD_CRASHLOG
        if (sd_crash_slice()) {
            worked = true;
            next_free_us = 0;
        }
#endif
        /* One queued card stat per turn, including between yields of a
         * long transfer, so a reconnect is not stuck behind an upload. */
        if (fs_watch_sd_slice()) {
            worked = true;
        }
        if (!worked) {
            sdw_set_phase("idle");
            sdw_idle(20000);
        }
    }
}

/* Idempotent: fs_migrate.c may start the worker early in boot, to move a
 * pre-PEX LittleFS through the card before the network comes up. */
void sd_init(void) {
    static bool started;
    if (started) { return; }
    started = true;
    sd_card_load_cfg();
    sdw_start(sd_core_worker_body);
}

void sd_ops_poll(void) __attribute__((weak));

void sd_poll(void) {
    sdw_service();
    if (sd_ops_poll) { sd_ops_poll(); }
}
