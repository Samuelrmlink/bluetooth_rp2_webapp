/* KM003C async .mencrypt DFU Flasher (METER_CMD_DFU_START / STATUS / BOOT_APP).
 *
 * Strictly non-blocking cooperative state machine (respects CONFIG_PEX_SLICE_MS):
 *   1. Opens staged .mencrypt file from LittleFS/SD/PSRAM via pex_fs_* (handles
 *      both synchronous lfs:/psram: returns and async sd: callbacks).
 *   2. Streams Qt QDataStream header via km_mencrypt_parser_t, validates model
 *      and HW 2.1 (LEGACY_APP_CEILING = 0x6fffe) vs HW 2.4 bounds, builds the
 *      68-byte 0x42 erase-and-arm descriptor packet.
 *   3. If target is in App mode: quiesces streaming, records (hub_addr, hub_port),
 *      sends JUMP_BOOT (0x09) and waits for detach, then waits up to 20 s for
 *      the bootloader (is_boot == 1) to re-enumerate on the SAME (hub_addr, hub_port).
 *   4. On bootloader: 1.5 s settle -> CONNECT (0x02) -> HEAD (0x40) -> 68 B 0x42
 *      erase-arm (never retries REJECTED!) -> 240 B chunk writes with SYNC (0x01)
 *      -> FINISHED (0x07) -> BOOT_RUN_APP (0x08).
 */
#include "km003c_internal.h"

#include <string.h>

#define DFU_JUMP_LEAVE_MS    3000u
#define DFU_WAIT_BOOT_MS     20000u
#define DFU_SETTLE_MS        1500u
#define DFU_CONNECT_RETRY_MS 500u
#define DFU_ERASE_TIMEOUT_MS 10000u
#define DFU_CHUNK_OUT_MS     4000u
#define DFU_SYNC_IN_MS       2000u
#define DFU_VERIFY_IN_MS     15000u
#define DFU_JUMP_SETTLE_MS   10000u

enum {
    DFU_SUB_IDLE = 0,
    DFU_SUB_WAIT_FS,
    DFU_SUB_SEND_OUT,
    DFU_SUB_WAIT_IN,
    DFU_SUB_DRAIN,
    DFU_SUB_WAIT_TIMER,
    DFU_SUB_WAIT_DETACH,
};

static struct {
    uint8_t  state;        /* enum km_dfu_state */
    uint8_t  sub;          /* DFU_SUB_* */
    uint8_t  result;       /* 0=running/idle, 1=ok, 2=error */
    uint8_t  tid;
    uint8_t  outer_try;
    uint8_t  inner_try;
    uint8_t  rx_tries;
    uint8_t  finished_pkt;
    uint8_t  raw_mode;     /* 1 = raw ciphertext file (skip .mencrypt header) */
    uint8_t  boot_reset_op;/* KM_PKT_BOOT_RUN_APP or KM_PKT_RESET */
    uint8_t  target_hub;
    uint8_t  target_port;
    uint8_t  target_slot;
    uint8_t  has_target;
    uint8_t  xfer_active;
    uint16_t xfer_gen;
    uint32_t target_handle;

    /* Device identity captured at start for HW 2.1 vs 2.4 check & status */
    char     dev_model[24];
    char     dev_hw[16];
    char     dev_serial[32];
    char     path[96];
    char     version[20];
    char     date[20];
    char     err[64];

    /* Firmware sizes & progress */
    uint32_t fw_size;
    uint32_t fw_crc;
    uint32_t sent;
    uint32_t total;

    /* Timers */
    uint64_t deadline_us;
    uint64_t wait_until_us;
    uint64_t jump_expected_us;

    /* Open file & streaming read carry buffer */
    int      fd;
    uint8_t  fs_busy;
    uint8_t  fs_eof;
    uint16_t carry_pos;
    uint16_t carry_len;
    uint8_t  carry[256];

    /* .mencrypt header parser + 68 B 0x42 packet + 240 B chunk buffer */
    km_mencrypt_parser_t mq;
    uint8_t  start_pkt[KM_DFU_START_PKT_LEN];
    uint8_t  tx_buf[KM_DFU_CHUNK_SIZE];
    uint16_t tx_fill;
    uint16_t tx_want;
    uint8_t  rx_buf[64];
} s_dfu;

static km003c_dev_t *dfu_dev(void) {
    if (!s_dfu.has_target || s_dfu.target_slot >= KM_MAX_DEVS) {
        return NULL;
    }
    km003c_dev_t *d = km003c_dev_at(s_dfu.target_slot);
    if (!d || d->st == KM_ST_FREE || d->handle != s_dfu.target_handle) {
        return NULL;
    }
    return d;
}

static void dfu_close_fs(void) {
    if (s_dfu.fd >= 0) {
        pex_fs_close(s_dfu.fd);
        s_dfu.fd = -1;
    }
    s_dfu.fs_busy = 0;
}

static void dfu_fail(const char *why) {
    dfu_close_fs();
    km003c_copy_str(s_dfu.err, sizeof(s_dfu.err), why ? why : "dfu failed");
    s_dfu.result = 2;
    s_dfu.state = KM_DFU_ERROR;
    s_dfu.sub = DFU_SUB_IDLE;
    s_dfu.xfer_active = 0;
    s_dfu.has_target = 0;
    pex_log(PEX_LOG_WARN, "km003c: dfu error: %s", s_dfu.err);
}

static void dfu_succeed(void) {
    dfu_close_fs();
    s_dfu.sent = s_dfu.total;
    s_dfu.result = 1;
    s_dfu.state = KM_DFU_DONE;
    s_dfu.sub = DFU_SUB_IDLE;
    s_dfu.xfer_active = 0;
    s_dfu.has_target = 0;
    pex_log(PEX_LOG_INFO, "km003c: dfu complete (%lu bytes, v%s)",
            (unsigned long)s_dfu.total, s_dfu.version);
}

static int dfu_submit_out(km003c_dev_t *d, uint8_t *buf, uint16_t len, uint32_t timeout_ms) {
    s_dfu.xfer_gen++;
    s_dfu.xfer_active = 1;
    s_dfu.sub = DFU_SUB_SEND_OUT;
    s_dfu.deadline_us = pex_us() + (uint64_t)timeout_ms * 1000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_DFU_OUT, d->slot, s_dfu.xfer_gen);
    int rc = pex_usb_xfer(d->handle, d->ep_out, buf, len, timeout_ms, tag);
    if (rc < 0) {
        s_dfu.xfer_active = 0;
    }
    return rc;
}

static int dfu_submit_in(km003c_dev_t *d, uint16_t len, uint32_t timeout_ms) {
    if (len > sizeof(s_dfu.rx_buf)) {
        len = (uint16_t)sizeof(s_dfu.rx_buf);
    }
    s_dfu.xfer_gen++;
    s_dfu.xfer_active = 1;
    s_dfu.sub = DFU_SUB_WAIT_IN;
    s_dfu.deadline_us = pex_us() + (uint64_t)timeout_ms * 1000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_DFU_IN, d->slot, s_dfu.xfer_gen);
    int rc = pex_usb_xfer(d->handle, d->ep_in, s_dfu.rx_buf, len, timeout_ms, tag);
    if (rc < 0) {
        s_dfu.xfer_active = 0;
    }
    return rc;
}

static void dfu_begin_boot_phase(km003c_dev_t *d) {
    s_dfu.has_target = 1;
    s_dfu.target_slot = d->slot;
    s_dfu.target_handle = d->handle;
    s_dfu.state = KM_DFU_SETTLE;
    s_dfu.sub = DFU_SUB_WAIT_TIMER;
    s_dfu.outer_try = 0;
    s_dfu.inner_try = 0;
    s_dfu.wait_until_us = pex_us() + (uint64_t)DFU_SETTLE_MS * 1000ull;
    pex_log(PEX_LOG_INFO, "km003c: dfu bootloader ready on %u.%u, settling",
            (unsigned)d->hub_addr, (unsigned)d->hub_port);
}

static void dfu_start_jump(km003c_dev_t *d) {
    km003c_quiesce_for_dfu(d);
    s_dfu.state = KM_DFU_JUMPING;
    s_dfu.outer_try++;
    km_ctrl_pack(s_dfu.tx_buf, KM_PKT_JUMP_BOOT, ++s_dfu.tid, 0);
    s_dfu.jump_expected_us = pex_us();
    if (dfu_submit_out(d, s_dfu.tx_buf, 4u, 1000u) < 0) {
        dfu_fail("jump: bulk OUT failed");
    }
}

static void dfu_start_boot_connect(km003c_dev_t *d) {
    s_dfu.state = KM_DFU_BOOT_CONNECT;
    s_dfu.inner_try++;
    s_dfu.tx_buf[0] = (uint8_t)KM_PKT_CONNECT;
    s_dfu.tx_buf[1] = s_dfu.inner_try;
    s_dfu.tx_buf[2] = 0u;
    s_dfu.tx_buf[3] = 0u;
    if (dfu_submit_out(d, s_dfu.tx_buf, 4u, 1500u) < 0) {
        dfu_fail("dfu connect OUT failed");
    }
}

static void dfu_start_head(km003c_dev_t *d) {
    s_dfu.state = KM_DFU_BOOT_HEAD;
    km_build_head(s_dfu.tx_buf, 1u);
    if (dfu_submit_out(d, s_dfu.tx_buf, KM_DFU_HEAD_PKT_LEN, 2000u) < 0) {
        dfu_fail("dfu HEAD OUT failed");
    }
}

static void dfu_start_erase_arm(km003c_dev_t *d) {
    s_dfu.state = KM_DFU_BOOT_ERASE_ARM;
    s_dfu.rx_tries = 0;
    if (dfu_submit_out(d, s_dfu.start_pkt, KM_DFU_START_PKT_LEN, 2000u) < 0) {
        dfu_fail("dfu 0x42 erase-arm OUT failed");
    }
}

static void dfu_start_reboot_app(km003c_dev_t *d) {
    s_dfu.state = KM_DFU_REBOOTING;
    s_dfu.outer_try++;
    s_dfu.inner_try = 0; /* 0 = CONNECT, 1 = op (0x08 or 0x04) */
    km_ctrl_pack(s_dfu.tx_buf, KM_PKT_CONNECT, ++s_dfu.tid, 0);
    if (dfu_submit_out(d, s_dfu.tx_buf, 4u, 1000u) < 0) {
        dfu_fail("boot-app CONNECT OUT failed");
    }
}

/* ---- Streaming FS read pump (works on both sync lfs:/psram: and async sd:) ---- */
static void dfu_pump_chunk(void);

static void on_dfu_fs_read(void *arg, int rc) {
    (void)arg;
    s_dfu.fs_busy = 0;
    if (s_dfu.state != KM_DFU_PARSE_FILE && s_dfu.state != KM_DFU_WRITING) {
        return;
    }
    if (rc < 0) {
        dfu_fail("firmware file read error");
        return;
    }
    if (rc == 0) {
        s_dfu.fs_eof = 1;
    } else {
        s_dfu.carry_pos = 0;
        s_dfu.carry_len = (uint16_t)rc;
    }

    if (s_dfu.state == KM_DFU_PARSE_FILE) {
        if (s_dfu.fs_eof) {
            dfu_fail("unexpected EOF in .mencrypt header");
            return;
        }
        size_t used = km_mencrypt_feed(&s_dfu.mq, s_dfu.carry, s_dfu.carry_len);
        s_dfu.carry_pos = (uint16_t)used;
        if (s_dfu.mq.state == KM_MQ_ERR) {
            dfu_fail(s_dfu.mq.err[0] ? s_dfu.mq.err : "bad .mencrypt header");
            return;
        }
        if (s_dfu.mq.state != KM_MQ_BODY) {
            /* Need more bytes for header */
            s_dfu.fs_busy = 1;
            int r = pex_fs_read(s_dfu.fd, s_dfu.carry, sizeof(s_dfu.carry), on_dfu_fs_read, NULL);
            if (r != PEX_EPENDING) {
                on_dfu_fs_read(NULL, r);
            }
            return;
        }
        /* Header parsed! Validate HW 2.1 vs HW 2.4 bounds and build 68 B 0x42 packet. */
        s_dfu.fw_size = s_dfu.mq.declared_size;
        s_dfu.fw_crc = s_dfu.mq.crc;
        s_dfu.total = s_dfu.mq.send_len;
        km003c_copy_str(s_dfu.version, sizeof(s_dfu.version), s_dfu.mq.version);
        km003c_copy_str(s_dfu.date, sizeof(s_dfu.date), s_dfu.mq.date);

        char why[64];
        if (km_dfu_check_compat(s_dfu.dev_model, s_dfu.dev_hw,
                                s_dfu.mq.model, s_dfu.version, s_dfu.fw_size,
                                why, sizeof(why)) != 0) {
            dfu_fail(why);
            return;
        }
        km_build_dfu_start(s_dfu.start_pkt, 1u, KM_DFU_APP_START,
                           s_dfu.fw_size, s_dfu.fw_crc,
                           s_dfu.mq.model[0] ? s_dfu.mq.model : "KM003C",
                           s_dfu.version, s_dfu.date, km003c_rand32());

        km003c_dev_t *d = dfu_dev();
        if (!d) {
            dfu_fail("meter detached before flash start");
            return;
        }
        s_dfu.outer_try = 0;
        if (d->is_boot) {
            dfu_begin_boot_phase(d);
        } else {
            dfu_start_jump(d);
        }
        return;
    }

    if (s_dfu.state == KM_DFU_WRITING) {
        dfu_pump_chunk();
    }
}

static void on_dfu_fs_open(void *arg, int rc) {
    (void)arg;
    s_dfu.fs_busy = 0;
    if (s_dfu.state != KM_DFU_PARSE_FILE) {
        if (rc >= 0) {
            pex_fs_close(rc);
        }
        return;
    }
    if (rc < 0) {
        dfu_fail("could not open firmware file");
        return;
    }
    s_dfu.fd = rc;
    s_dfu.fs_eof = 0;
    s_dfu.carry_pos = 0;
    s_dfu.carry_len = 0;

    if (s_dfu.raw_mode) {
        int32_t fsz = pex_fs_size(s_dfu.fd);
        if (fsz <= 0) {
            dfu_fail("staged firmware file is empty");
            return;
        }
        uint32_t sz = s_dfu.fw_size ? s_dfu.fw_size : (uint32_t)fsz;
        uint32_t rounded = (sz + 15u) & ~15u;
        s_dfu.fw_size = sz;
        s_dfu.total = (rounded <= (uint32_t)fsz) ? rounded : (uint32_t)fsz;
        char why[64];
        if (km_dfu_check_compat(s_dfu.dev_model, s_dfu.dev_hw,
                                "KM003C", s_dfu.version, s_dfu.fw_size,
                                why, sizeof(why)) != 0) {
            dfu_fail(why);
            return;
        }
        km_build_dfu_start(s_dfu.start_pkt, 1u, KM_DFU_APP_START,
                           s_dfu.fw_size, s_dfu.fw_crc,
                           "KM003C", s_dfu.version, s_dfu.date, km003c_rand32());
        km003c_dev_t *d = dfu_dev();
        if (!d) {
            dfu_fail("meter detached before flash start");
            return;
        }
        s_dfu.outer_try = 0;
        if (d->is_boot) {
            dfu_begin_boot_phase(d);
        } else {
            dfu_start_jump(d);
        }
        return;
    }

    km_mencrypt_init(&s_dfu.mq);
    s_dfu.fs_busy = 1;
    int r = pex_fs_read(s_dfu.fd, s_dfu.carry, sizeof(s_dfu.carry), on_dfu_fs_read, NULL);
    if (r != PEX_EPENDING) {
        on_dfu_fs_read(NULL, r);
    }
}

static void dfu_pump_chunk(void) {
    km003c_dev_t *d = dfu_dev();
    if (!d) {
        dfu_fail("bootloader detached mid-write");
        return;
    }
    if (s_dfu.finished_pkt || s_dfu.sent >= s_dfu.total) {
        if (s_dfu.finished_pkt) {
            s_dfu.outer_try = 0;
            s_dfu.boot_reset_op = (uint8_t)KM_PKT_BOOT_RUN_APP;
            dfu_start_reboot_app(d);
        } else {
            s_dfu.state = KM_DFU_VERIFYING;
            s_dfu.rx_tries = 0;
            if (dfu_submit_in(d, 8u, DFU_VERIFY_IN_MS) < 0) {
                dfu_fail("verify IN failed");
            }
        }
        return;
    }

    if (s_dfu.tx_want == 0u) {
        uint32_t rem = s_dfu.total - s_dfu.sent;
        s_dfu.tx_want = (uint16_t)(rem > KM_DFU_CHUNK_SIZE ? KM_DFU_CHUNK_SIZE : rem);
        s_dfu.tx_fill = 0;
    }

    while (s_dfu.tx_fill < s_dfu.tx_want) {
        if (s_dfu.carry_pos < s_dfu.carry_len) {
            uint16_t avail = (uint16_t)(s_dfu.carry_len - s_dfu.carry_pos);
            uint16_t need = (uint16_t)(s_dfu.tx_want - s_dfu.tx_fill);
            uint16_t take = avail < need ? avail : need;
            memcpy(s_dfu.tx_buf + s_dfu.tx_fill, s_dfu.carry + s_dfu.carry_pos, take);
            s_dfu.carry_pos = (uint16_t)(s_dfu.carry_pos + take);
            s_dfu.tx_fill = (uint16_t)(s_dfu.tx_fill + take);
            continue;
        }
        if (s_dfu.fs_eof) {
            dfu_fail("truncated firmware file");
            return;
        }
        s_dfu.sub = DFU_SUB_WAIT_FS;
        s_dfu.fs_busy = 1;
        int r = pex_fs_read(s_dfu.fd, s_dfu.carry, sizeof(s_dfu.carry), on_dfu_fs_read, NULL);
        if (r != PEX_EPENDING) {
            on_dfu_fs_read(NULL, r);
        }
        return;
    }

    /* Full chunk ready — transmit over Bulk OUT */
    s_dfu.rx_tries = 0;
    if (dfu_submit_out(d, s_dfu.tx_buf, s_dfu.tx_want, DFU_CHUNK_OUT_MS) < 0) {
        dfu_fail("chunk bulk OUT failed");
    }
}

/* ---- Public lifecycle & USB event hooks ---------------------------------- */

void km003c_dfu_init(void) {
    memset(&s_dfu, 0, sizeof(s_dfu));
    s_dfu.fd = -1;
}

void km003c_dfu_deinit(void) {
    dfu_close_fs();
    s_dfu.state = KM_DFU_IDLE;
    s_dfu.sub = DFU_SUB_IDLE;
    s_dfu.has_target = 0;
    s_dfu.xfer_active = 0;
}

int km003c_dfu_is_busy(void) {
    return s_dfu.state != KM_DFU_IDLE &&
           s_dfu.state != KM_DFU_DONE &&
           s_dfu.state != KM_DFU_ERROR;
}

int km003c_dfu_is_active_for(const km003c_dev_t *dev) {
    if (!dev || !km003c_dfu_is_busy()) {
        return 0;
    }
    return s_dfu.has_target && s_dfu.target_slot == dev->slot && s_dfu.target_handle == dev->handle;
}

int km003c_dfu_jump_settling(uint64_t now_us) {
    return s_dfu.jump_expected_us != 0u &&
           (now_us - s_dfu.jump_expected_us) < (uint64_t)DFU_JUMP_SETTLE_MS * 1000ull;
}

void km003c_dfu_on_attach(km003c_dev_t *dev) {
    if (!dev || !dev->is_boot) {
        return;
    }
    if (s_dfu.state == KM_DFU_WAIT_BOOT &&
        dev->hub_addr == s_dfu.target_hub && dev->hub_port == s_dfu.target_port) {
        dfu_begin_boot_phase(dev);
    }
}

void km003c_dfu_on_detach(km003c_dev_t *dev) {
    if (!dev || !s_dfu.has_target || dev->handle != s_dfu.target_handle) {
        return;
    }
    s_dfu.xfer_active = 0;
    if (s_dfu.state == KM_DFU_JUMPING) {
        /* App left the bus after JUMP_BOOT -> wait for bootloader on same port! */
        s_dfu.has_target = 0;
        s_dfu.state = KM_DFU_WAIT_BOOT;
        s_dfu.sub = DFU_SUB_WAIT_TIMER;
        s_dfu.wait_until_us = pex_us() + (uint64_t)DFU_WAIT_BOOT_MS * 1000ull;
        pex_log(PEX_LOG_INFO, "km003c: app detached, waiting for bootloader on %u.%u",
                (unsigned)s_dfu.target_hub, (unsigned)s_dfu.target_port);
        return;
    }
    if (s_dfu.state == KM_DFU_REBOOTING) {
        /* Bootloader reset into new app cleanly! */
        dfu_succeed();
        return;
    }
    if (km003c_dfu_is_busy()) {
        dfu_fail("meter detached during DFU");
    }
}

void km003c_dfu_on_xfer_done(km003c_dev_t *d, uint8_t kind, int8_t status,
                             const uint8_t *data, uint32_t actual_len) {
    (void)kind;
    if (!km003c_dfu_is_active_for(d)) {
        return;
    }
    s_dfu.xfer_active = 0;
    const uint8_t *rx = data ? data : s_dfu.rx_buf;

    if (s_dfu.state == KM_DFU_JUMPING) {
        if (status != PEX_USB_OK) {
            if (s_dfu.outer_try < 3u) {
                dfu_start_jump(d);
            } else {
                dfu_fail("jump: bulk OUT failed");
            }
            return;
        }
        /* Wait up to DFU_JUMP_LEAVE_MS for the app device to detach */
        s_dfu.sub = DFU_SUB_WAIT_DETACH;
        s_dfu.wait_until_us = pex_us() + (uint64_t)DFU_JUMP_LEAVE_MS * 1000ull;
        return;
    }

    if (s_dfu.state == KM_DFU_BOOT_CONNECT) {
        if (s_dfu.sub == DFU_SUB_SEND_OUT) {
            if (status == PEX_USB_OK) {
                if (dfu_submit_in(d, 64u, 1500u) == 0) {
                    return;
                }
            }
        } else if (s_dfu.sub == DFU_SUB_WAIT_IN) {
            if (status == PEX_USB_OK && actual_len >= 1u && (rx[0] & 0x7fu) == KM_PKT_ACCEPT) {
                dfu_start_head(d);
                return;
            }
        }
        /* Retry CONNECT (3 inner x 5 outer) */
        if (s_dfu.inner_try < 3u) {
            s_dfu.sub = DFU_SUB_WAIT_TIMER;
            s_dfu.wait_until_us = pex_us() + 20000ull;
        } else if (s_dfu.outer_try + 1u < 5u) {
            s_dfu.outer_try++;
            s_dfu.inner_try = 0;
            s_dfu.sub = DFU_SUB_WAIT_TIMER;
            s_dfu.wait_until_us = pex_us() + (uint64_t)DFU_CONNECT_RETRY_MS * 1000ull;
        } else {
            dfu_fail("bootloader did not accept CONNECT");
        }
        return;
    }

    if (s_dfu.state == KM_DFU_BOOT_HEAD) {
        if (s_dfu.sub == DFU_SUB_SEND_OUT) {
            if (status != PEX_USB_OK) {
                dfu_fail("dfu HEAD OUT failed");
                return;
            }
            if (dfu_submit_in(d, 64u, 2000u) < 0) {
                dfu_fail("dfu HEAD IN failed");
            }
            return;
        }
        /* Reply to HEAD is discarded; proceed directly to 68 B 0x42 erase-arm */
        dfu_start_erase_arm(d);
        return;
    }

    if (s_dfu.state == KM_DFU_BOOT_ERASE_ARM) {
        if (s_dfu.sub == DFU_SUB_SEND_OUT) {
            if (status != PEX_USB_OK) {
                dfu_fail("dfu 0x42 send failed");
                return;
            }
            s_dfu.rx_tries = 0;
            if (dfu_submit_in(d, 64u, DFU_ERASE_TIMEOUT_MS) < 0) {
                dfu_fail("dfu 0x42 IN failed");
            }
            return;
        }
        if (status == PEX_USB_OK && actual_len >= 1u) {
            uint8_t t = (uint8_t)(rx[0] & 0x7fu);
            if (t == KM_PKT_ACCEPT) {
                /* Bootloader erased and armed! Begin streaming 240 B chunks */
                s_dfu.state = KM_DFU_WRITING;
                s_dfu.tx_want = 0;
                s_dfu.tx_fill = 0;
                s_dfu.finished_pkt = 0;
                dfu_pump_chunk();
                return;
            }
            if (t == KM_PKT_REJECTED) {
                /* NEVER retry a rejected 0x42 (would re-erase / wedge bootloader) */
                dfu_fail("bootloader rejected 0x42 descriptor");
                return;
            }
        }
        if (++s_dfu.rx_tries < 5u) {
            if (dfu_submit_in(d, 64u, DFU_ERASE_TIMEOUT_MS) == 0) {
                return;
            }
        }
        dfu_fail("no ACCEPT after 0x42 erase-arm");
        return;
    }

    if (s_dfu.state == KM_DFU_WRITING) {
        if (s_dfu.sub == DFU_SUB_SEND_OUT) {
            if (status != PEX_USB_OK) {
                dfu_fail("bulk OUT failed during write");
                return;
            }
            s_dfu.rx_tries = 0;
            if (dfu_submit_in(d, 8u, DFU_SYNC_IN_MS) < 0) {
                dfu_fail("SYNC IN submit failed");
            }
            return;
        }
        if (status == PEX_USB_OK && actual_len >= 1u) {
            uint8_t t = (uint8_t)(rx[0] & 0x7fu);
            s_dfu.sent += s_dfu.tx_want;
            s_dfu.tx_want = 0;
            s_dfu.tx_fill = 0;
            km003c_notify_heartbeat(d);
            if (t == KM_PKT_FINISHED) {
                s_dfu.finished_pkt = 1;
                dfu_pump_chunk();
                return;
            }
            if (t == KM_PKT_SYNC) {
                dfu_pump_chunk();
                return;
            }
            dfu_fail("bad reply during write (expected SYNC)");
            return;
        }
        if (++s_dfu.rx_tries < 5u) {
            if (dfu_submit_in(d, 8u, DFU_SYNC_IN_MS) == 0) {
                return;
            }
        }
        dfu_fail("no SYNC from bootloader");
        return;
    }

    if (s_dfu.state == KM_DFU_VERIFYING) {
        if (status == PEX_USB_OK && actual_len >= 1u && (rx[0] & 0x7fu) == KM_PKT_FINISHED) {
            s_dfu.outer_try = 0;
            s_dfu.boot_reset_op = (uint8_t)KM_PKT_BOOT_RUN_APP;
            dfu_start_reboot_app(d);
            return;
        }
        if (++s_dfu.rx_tries < 3u) {
            if (dfu_submit_in(d, 8u, DFU_VERIFY_IN_MS) == 0) {
                return;
            }
        }
        dfu_fail("no FINISHED (CRC verification failed)");
        return;
    }

    if (s_dfu.state == KM_DFU_REBOOTING) {
        if (s_dfu.inner_try == 0u) {
            /* CONNECT step */
            if (s_dfu.sub == DFU_SUB_SEND_OUT && status == PEX_USB_OK) {
                if (dfu_submit_in(d, 64u, 1000u) == 0) {
                    return;
                }
            }
            /* Send BOOT_RUN_APP (0x08) or BOOT_RESET_DFU (0x04) */
            s_dfu.inner_try = 1u;
            km_ctrl_pack(s_dfu.tx_buf, s_dfu.boot_reset_op, ++s_dfu.tid, 0);
            if (dfu_submit_out(d, s_dfu.tx_buf, 4u, 1000u) < 0) {
                dfu_fail("boot-app reset OUT failed");
            }
            return;
        }
        /* Wait for bootloader to leave the bus */
        s_dfu.sub = DFU_SUB_WAIT_DETACH;
        s_dfu.wait_until_us = pex_us() + (uint64_t)DFU_JUMP_LEAVE_MS * 1000ull;
    }
}

void km003c_dfu_tick(uint64_t now_us) {
    if (!km003c_dfu_is_busy()) {
        return;
    }
    if (s_dfu.state == KM_DFU_WAIT_BOOT) {
        if (now_us >= s_dfu.wait_until_us) {
            dfu_fail("bootloader did not appear on expected port");
        }
        return;
    }

    km003c_dev_t *d = dfu_dev();
    if (!d && s_dfu.state != KM_DFU_WAIT_BOOT) {
        dfu_fail("target meter disappeared");
        return;
    }

    if (s_dfu.sub == DFU_SUB_WAIT_TIMER && now_us >= s_dfu.wait_until_us) {
        if (s_dfu.state == KM_DFU_SETTLE || s_dfu.state == KM_DFU_BOOT_CONNECT) {
            dfu_start_boot_connect(d);
        }
        return;
    }

    if (s_dfu.sub == DFU_SUB_WAIT_DETACH && now_us >= s_dfu.wait_until_us) {
        if (s_dfu.state == KM_DFU_JUMPING) {
            if (s_dfu.outer_try < 3u) {
                dfu_start_jump(d);
            } else {
                dfu_fail("jump: meter did not enter bootloader");
            }
        } else if (s_dfu.state == KM_DFU_REBOOTING) {
            if (s_dfu.outer_try < 3u) {
                dfu_start_reboot_app(d);
            } else {
                dfu_fail("bootloader did not reboot into app");
            }
        }
    }
}

/* ---- Control command handlers -------------------------------------------- */

static const char *dfu_state_name(uint8_t st) {
    if (st == KM_DFU_PARSE_FILE)     { return "parsing"; }
    if (st == KM_DFU_JUMPING)        { return "jumping"; }
    if (st == KM_DFU_WAIT_BOOT)      { return "waiting_boot"; }
    if (st == KM_DFU_SETTLE ||
        st == KM_DFU_BOOT_CONNECT ||
        st == KM_DFU_BOOT_HEAD ||
        st == KM_DFU_BOOT_ERASE_ARM) { return "arming"; }
    if (st == KM_DFU_WRITING)        { return "writing"; }
    if (st == KM_DFU_VERIFYING)      { return "verifying"; }
    if (st == KM_DFU_REBOOTING)      { return "rebooting"; }
    if (st == KM_DFU_DONE)           { return "done"; }
    if (st == KM_DFU_ERROR)          { return "error"; }
    return "idle";
}

static const char *dfu_stage_name(uint8_t st) {
    if (st == KM_DFU_PARSE_FILE)     { return "parsing"; }
    if (st == KM_DFU_JUMPING)        { return "jumping"; }
    if (st == KM_DFU_WAIT_BOOT)      { return "waiting_boot"; }
    if (st == KM_DFU_SETTLE)         { return "settle"; }
    if (st == KM_DFU_BOOT_CONNECT)   { return "connect"; }
    if (st == KM_DFU_BOOT_HEAD)      { return "head"; }
    if (st == KM_DFU_BOOT_ERASE_ARM) { return "erase_arm"; }
    if (st == KM_DFU_WRITING)        { return "writing"; }
    if (st == KM_DFU_VERIFYING)      { return "verifying"; }
    if (st == KM_DFU_REBOOTING)      { return "rebooting"; }
    if (st == KM_DFU_DONE)           { return "done"; }
    if (st == KM_DFU_ERROR)          { return "error"; }
    return "idle";
}

static void dfu_capture_serial(const km003c_dev_t *dev) {
    if (!dev) { s_dfu.dev_serial[0] = '\0'; return; }
    if (dev->serial[0]) {
        km003c_copy_str(s_dfu.dev_serial, sizeof(s_dfu.dev_serial), dev->serial);
    } else if (dev->have_hwid) {
        pex_snprintf(s_dfu.dev_serial, sizeof(s_dfu.dev_serial),
                     "%02X%02X%02X%02X%02X%02X",
                     dev->hwid[0], dev->hwid[1], dev->hwid[2],
                     dev->hwid[3], dev->hwid[4], dev->hwid[5]);
    } else {
        pex_snprintf(s_dfu.dev_serial, sizeof(s_dfu.dev_serial), "km003c-%u-%u",
                     (unsigned)dev->hub_addr, (unsigned)dev->hub_port);
    }
}

int km003c_dfu_cmd_start(km003c_dev_t *dev, const char *params_json,
                         char *out_json, size_t out_cap) {
    if (!dev || dev->st == KM_ST_FREE) {
        return km003c_write_err_json(out_json, out_cap, "no meter attached");
    }
    if (!dev->is_boot && dev->st != KM_ST_READY) {
        return km003c_write_err_json(out_json, out_cap, "meter handshake not complete");
    }
    if (km003c_dfu_is_busy()) {
        return km003c_write_err_json(out_json, out_cap, "a DFU flash is already running");
    }

    char path[96] = "lfs:/var/fw.mencrypt";
    int raw = 0;
    int64_t rsize = 0, rcrc = 0;
    char rver[20] = "", rdate[20] = "";
    if (params_json && params_json[0]) {
        pex_json_str(params_json, "path", path, sizeof(path));
        pex_json_bool(params_json, "raw", &raw);
        pex_json_int(params_json, "size", &rsize);
        pex_json_int(params_json, "crc", &rcrc);
        pex_json_str(params_json, "version", rver, sizeof(rver));
        pex_json_str(params_json, "date", rdate, sizeof(rdate));
    }

    km003c_dfu_deinit();
    s_dfu.fd = -1;
    s_dfu.state = KM_DFU_PARSE_FILE;
    s_dfu.sub = DFU_SUB_WAIT_FS;
    s_dfu.result = 0;
    s_dfu.raw_mode = (uint8_t)(raw ? 1 : 0);
    s_dfu.fw_size = (rsize > 0) ? (uint32_t)rsize : 0u;
    s_dfu.fw_crc = (uint32_t)rcrc;
    km003c_copy_str(s_dfu.version, sizeof(s_dfu.version), rver);
    km003c_copy_str(s_dfu.date, sizeof(s_dfu.date), rdate);
    km003c_copy_str(s_dfu.path, sizeof(s_dfu.path), path);
    km003c_copy_str(s_dfu.dev_model, sizeof(s_dfu.dev_model), dev->model);
    km003c_copy_str(s_dfu.dev_hw, sizeof(s_dfu.dev_hw), dev->hw);
    dfu_capture_serial(dev);
    s_dfu.err[0] = '\0';
    s_dfu.sent = 0;
    s_dfu.total = 0;
    s_dfu.has_target = 1;
    s_dfu.target_slot = dev->slot;
    s_dfu.target_handle = dev->handle;
    s_dfu.target_hub = dev->hub_addr;
    s_dfu.target_port = dev->hub_port;

    s_dfu.fs_busy = 1;
    int rc = pex_fs_open(s_dfu.path, PEX_FS_READ, on_dfu_fs_open, NULL);
    if (rc != PEX_EPENDING) {
        on_dfu_fs_open(NULL, rc);
    }

    if (s_dfu.state == KM_DFU_ERROR) {
        return km003c_write_err_json(out_json, out_cap, s_dfu.err);
    }

    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_bool(&w, "started", 1);
    pex_jw_str(&w, "state", dfu_state_name(s_dfu.state));
    pex_jw_str(&w, "path", s_dfu.path);
    pex_jw_int(&w, "hub_addr", s_dfu.target_hub);
    pex_jw_int(&w, "hub_port", s_dfu.target_port);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

int km003c_dfu_cmd_status(char *out_json, size_t out_cap) {
    uint32_t pct = s_dfu.total ? (uint32_t)(((uint64_t)s_dfu.sent * 100ull) / s_dfu.total) : 0u;
    if (pct > 100u) {
        pct = 100u;
    }
    int active = km003c_dfu_is_busy();
    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_bool(&w, "active", active);
    pex_jw_bool(&w, "running", active);
    pex_jw_str(&w, "state", dfu_state_name(s_dfu.state));
    pex_jw_str(&w, "stage", dfu_stage_name(s_dfu.state));
    pex_jw_int(&w, "sent", s_dfu.sent);
    pex_jw_int(&w, "total", s_dfu.total);
    pex_jw_int(&w, "bytes_sent", s_dfu.sent);
    pex_jw_int(&w, "bytes_total", s_dfu.total);
    pex_jw_int(&w, "pct", pct);
    pex_jw_int(&w, "result", s_dfu.result);
    pex_jw_str(&w, "serial", s_dfu.dev_serial);
    pex_jw_str(&w, "version", s_dfu.version);
    pex_jw_str(&w, "path", s_dfu.path);
    pex_jw_int(&w, "hub_addr", s_dfu.target_hub);
    pex_jw_int(&w, "hub_port", s_dfu.target_port);
    pex_jw_str(&w, "error", s_dfu.err);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

int km003c_dfu_cmd_boot_app(km003c_dev_t *dev, const char *params_json,
                            char *out_json, size_t out_cap) {
    if (!dev || dev->st == KM_ST_FREE) {
        return km003c_write_err_json(out_json, out_cap, "no meter attached");
    }
    if (!dev->is_boot) {
        return km003c_write_err_json(out_json, out_cap, "meter is not in bootloader mode");
    }
    if (km003c_dfu_is_busy()) {
        return km003c_write_err_json(out_json, out_cap, "a DFU flash is already running");
    }
    int stay_dfu = 0;
    if (params_json && params_json[0]) {
        pex_json_bool(params_json, "dfu", &stay_dfu);
    }

    km003c_dfu_deinit();
    s_dfu.fd = -1;
    s_dfu.has_target = 1;
    s_dfu.target_slot = dev->slot;
    s_dfu.target_handle = dev->handle;
    s_dfu.target_hub = dev->hub_addr;
    s_dfu.target_port = dev->hub_port;
    dfu_capture_serial(dev);
    s_dfu.outer_try = 0;
    s_dfu.boot_reset_op = (uint8_t)(stay_dfu ? KM_PKT_RESET : KM_PKT_BOOT_RUN_APP);
    dfu_start_reboot_app(dev);

    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_str(&w, "op", stay_dfu ? "boot_dfu" : "boot_app");
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}
