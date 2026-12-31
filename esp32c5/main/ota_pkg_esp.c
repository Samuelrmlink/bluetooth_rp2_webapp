/*
 * ESP32-C5 / ESP32-C6 platform adapter for BTGW-OTA v1 (.ota.tar) and Self-TBYB.
 */
#include "ota_pkg_esp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "autoconf.h"
#include "board.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "lwip/inet_chksum.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/opt.h"
#include "lwip/pbuf.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip4.h"
#include "lwip/raw.h"
#include "lwip/tcpip.h"

#include "ble_pex.h"
#include "fs_lfs.h"
#include "http_api.h"
#include "img_mgmt.h"
#include "net/eth_w5500.h"
#include "net/wg.h"
#include "ota/ota_tbyb.h"
#include "pex_host.h"
#include "pex_rt.h"
#include "wifi_sta.h"
#if CONFIG_BTGW_SD_SPI
#include "sd_c5.h"
#endif

static const char *TAG = "ota_pkg";

/* ---- Lock protecting s_pkg / s_tbyb / s_last ------------------------------ */

static SemaphoreHandle_t s_mu;
static StaticSemaphore_t s_mu_buf;
static portMUX_TYPE s_mu_init = portMUX_INITIALIZER_UNLOCKED;

static void pkg_lock(void) {
    if (!s_mu) {
        portENTER_CRITICAL(&s_mu_init);
        if (!s_mu) s_mu = xSemaphoreCreateRecursiveMutexStatic(&s_mu_buf);
        portEXIT_CRITICAL(&s_mu_init);
    }
    xSemaphoreTakeRecursive(s_mu, portMAX_DELAY);
}

static void pkg_unlock(void) {
    xSemaphoreGiveRecursive(s_mu);
}

static uint32_t now_ms_esp(void) {
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

/* ---- LittleFS handle wrapper for ota_pkg_io_t / ota_tbyb_io_t ------------- */

typedef struct {
    bool     is_write;
    fs_rd_t *rd;
    fs_wr_t *wr;
    uint32_t off;
    uint32_t size;
} esp_fs_h_t;

static void *e_fs_open_read(void *ctx, const char *path, size_t *out_size) {
    (void)ctx;
    uint32_t sz = 0;
    fs_rd_t *rd = fs_open_read(path, &sz);
    if (!rd) return NULL;
    esp_fs_h_t *h = (esp_fs_h_t *)calloc(1, sizeof *h);
    if (!h) {
        fs_close_read(rd);
        return NULL;
    }
    h->rd = rd;
    h->size = sz;
    if (out_size) *out_size = sz;
    return h;
}

static int e_fs_read(void *ctx, void *handle, uint8_t *buf, size_t len) {
    (void)ctx;
    esp_fs_h_t *h = (esp_fs_h_t *)handle;
    if (!h || h->is_write || !h->rd) return -1;
    if (h->off >= h->size || len == 0) return 0;
    uint32_t rem = h->size - h->off;
    uint32_t want = len < rem ? (uint32_t)len : rem;
    int r = fs_pread(h->rd, h->off, buf, want);
    if (r < 0) return -1;
    h->off += (uint32_t)r;
    return r;
}

static int e_fs_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len) {
    (void)ctx;
    uint32_t sz = 0;
    fs_rd_t *rd = fs_open_read(path, &sz);
    if (!rd) return -1;
    if (off >= sz || len == 0) {
        fs_close_read(rd);
        return 0;
    }
    uint32_t rem = sz - off;
    uint32_t want = len < rem ? (uint32_t)len : rem;
    int r = fs_pread(rd, off, buf, want);
    fs_close_read(rd);
    return r;
}

static void *e_fs_open_write(void *ctx, const char *path) {
    (void)ctx;
    fs_wr_t *wr = fs_open_write(path);
    if (!wr) return NULL;
    esp_fs_h_t *h = (esp_fs_h_t *)calloc(1, sizeof *h);
    if (!h) {
        (void)fs_close_write(wr, true);
        return NULL;
    }
    h->is_write = true;
    h->wr = wr;
    return h;
}

static int e_fs_write(void *ctx, void *handle, const uint8_t *data, size_t len) {
    (void)ctx;
    esp_fs_h_t *h = (esp_fs_h_t *)handle;
    if (!h || !h->is_write || !h->wr) return -1;
    return fs_pwrite(h->wr, data, (uint32_t)len) == 0 ? (int)len : -1;
}

static int e_fs_close(void *ctx, void *handle, bool abort_write) {
    (void)ctx;
    esp_fs_h_t *h = (esp_fs_h_t *)handle;
    if (!h) return 0;
    int rc = 0;
    if (h->is_write) {
        rc = fs_close_write(h->wr, abort_write);
    } else {
        fs_close_read(h->rd);
    }
    free(h);
    return rc;
}

static int e_fs_replace(void *ctx, const char *src, const char *dst) {
    (void)ctx;
    return fs_replace(src, dst);
}

static int e_fs_remove(void *ctx, const char *path) {
    (void)ctx;
    return fs_delete(path);
}

static int e_fs_mkdir(void *ctx, const char *path) {
    (void)ctx;
    return fs_mkdir_p(path);
}

static int e_fs_stat(void *ctx, const char *path, size_t *out_size) {
    (void)ctx;
    return fs_stat(path, out_size) ? 0 : -1;
}

static uint32_t e_fs_free_bytes(void *ctx) {
    (void)ctx;
    uint32_t used = 0, total = 0;
    if (fs_usage(&used, &total, NULL, NULL, NULL) != 0 || used >= total) return 0;
    return total - used;
}

/* ---- Optional SD card VFS adapter (Mode A) -------------------------------- */

#if CONFIG_BTGW_SD_SPI
static bool sd_rel_to_vfs(const char *path, char *vpath, size_t cap) {
    if (!path || !sd_c5_mounted()) return false;
    const char *rel = path;
    if (strncmp(rel, "sd:/", 4) == 0) rel += 4;
    else if (strncmp(rel, "sd:", 3) == 0) rel += 3;
    return sd_c5_vfs_path(rel, vpath, cap);
}

static int e_sd_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len) {
    (void)ctx;
    char vpath[128];
    if (!sd_rel_to_vfs(path, vpath, sizeof vpath)) return -1;
    FILE *fp = fopen(vpath, "rb");
    if (!fp) return -1;
    int got = -1;
    if (fseek(fp, (long)off, SEEK_SET) == 0) {
        size_t n = fread(buf, 1, len, fp);
        if (n > 0 || feof(fp)) got = (int)n;
    }
    fclose(fp);
    return got;
}

static uint32_t e_sd_free_bytes(void *ctx) {
    (void)ctx;
    uint64_t used = 0, total = 0;
    if (!sd_c5_mounted() || !sd_c5_usage(&used, &total) || used >= total) return 0;
    uint64_t avail = total - used;
    return avail > 0xFFFFFFFFULL ? 0xFFFFFFFFu : (uint32_t)avail;
}
#endif

/* ---- ECDSA P-256 verification & Pipe Protocol event emitter --------------- */

static bool e_ecdsa_verify(void *ctx, const uint8_t hash32[32], const uint8_t sig64[64]) {
    (void)ctx;
    return img_mgmt_verify_sig(hash32, sig64);
}

static void e_emit_event(void *ctx, const char *ev_name, const char *json_payload) {
    (void)ctx;
    if (ev_name && json_payload) {
        http_api_emit(ev_name, json_payload);
    }
}

/* ---- Non-blocking lwIP ICMP Echo probe (under LOCK_TCPIP_CORE) ------------ */

#if LWIP_RAW
#define OTA_TBYB_PING_ID 0xB740u

static struct {
    struct raw_pcb *pcb;
    ip4_addr_t      target;
    char            host[64];
    uint16_t        seq;
    uint16_t        ok_count;
    uint32_t        last_sent_ms;
} s_ping;

static u8_t ping_recv_cb(void *arg, struct raw_pcb *pcb, struct pbuf *p, const ip_addr_t *addr) {
    (void)arg;
    (void)pcb;
    if (!p || !addr || !IP_IS_V4(addr)) return 0;
    if (p->tot_len < (u16_t)(IP_HLEN + sizeof(struct icmp_echo_hdr))) return 0;
    uint8_t ip_ver_ihl = 0;
    pbuf_copy_partial(p, &ip_ver_ihl, 1, 0);
    uint16_t ihl = (uint16_t)((ip_ver_ihl & 0x0Fu) * 4u);
    if (p->tot_len < (u16_t)(ihl + sizeof(struct icmp_echo_hdr))) return 0;
    struct icmp_echo_hdr ie;
    pbuf_copy_partial(p, &ie, sizeof ie, ihl);
    if (ie.type == ICMP_ER && lwip_ntohs(ie.id) == OTA_TBYB_PING_ID &&
        ip4_addr_cmp(ip_2_ip4(addr), &s_ping.target)) {
        s_ping.ok_count++;
    }
    return 0;
}

static void ping_reset_locked(void) {
    if (s_ping.pcb) {
        raw_remove(s_ping.pcb);
        s_ping.pcb = NULL;
    }
    memset(&s_ping, 0, sizeof s_ping);
}

static void ping_reset(void) {
    LOCK_TCPIP_CORE();
    ping_reset_locked();
    UNLOCK_TCPIP_CORE();
}

static ota_gate_state_t e_probe_icmp(void *ctx, const char *host, uint16_t count,
                                     uint16_t interval_ms, uint32_t now_ms, uint16_t *out_ok) {
    (void)ctx;
    if (!host || !host[0]) return OTA_GATE_FAIL;
    if (count == 0) count = 2;
    if (interval_ms < 250) interval_ms = 2000;

    LOCK_TCPIP_CORE();
    if (strcmp(s_ping.host, host) != 0) {
        ping_reset_locked();
        if (!ip4addr_aton(host, &s_ping.target)) {
            UNLOCK_TCPIP_CORE();
            return OTA_GATE_FAIL;
        }
        snprintf(s_ping.host, sizeof s_ping.host, "%s", host);
        s_ping.pcb = raw_new(IP_PROTO_ICMP);
        if (!s_ping.pcb) {
            UNLOCK_TCPIP_CORE();
            return OTA_GATE_PROBING;
        }
        raw_recv(s_ping.pcb, ping_recv_cb, NULL);
        raw_bind(s_ping.pcb, IP_ADDR_ANY);
    }

    uint16_t ok = s_ping.ok_count;
    if (out_ok) *out_ok = ok;
    if (ok >= count) {
        UNLOCK_TCPIP_CORE();
        return OTA_GATE_PASS;
    }

    if (s_ping.last_sent_ms == 0 || (uint32_t)(now_ms - s_ping.last_sent_ms) >= interval_ms) {
        s_ping.last_sent_ms = now_ms ? now_ms : 1u;
        const u16_t len = (u16_t)(sizeof(struct icmp_echo_hdr) + 8u);
        struct pbuf *p = pbuf_alloc(PBUF_IP, len, PBUF_RAM);
        if (p) {
            struct icmp_echo_hdr *e = (struct icmp_echo_hdr *)p->payload;
            ICMPH_TYPE_SET(e, ICMP_ECHO);
            ICMPH_CODE_SET(e, 0);
            e->chksum = 0;
            e->id = lwip_htons(OTA_TBYB_PING_ID);
            e->seqno = lwip_htons(++s_ping.seq);
            memset((uint8_t *)p->payload + sizeof *e, 0xA5, 8u);
            e->chksum = inet_chksum(e, len);
            ip_addr_t dst;
            ip_addr_copy_from_ip4(dst, s_ping.target);
            (void)raw_sendto(s_ping.pcb, p, &dst);
            pbuf_free(p);
        }
    }
    UNLOCK_TCPIP_CORE();
    return OTA_GATE_PROBING;
}
#else
static void ping_reset(void) {}
static ota_gate_state_t e_probe_icmp(void *ctx, const char *host, uint16_t count,
                                     uint16_t interval_ms, uint32_t now_ms, uint16_t *out_ok) {
    (void)ctx; (void)host; (void)count; (void)interval_ms; (void)now_ms;
    if (out_ok) *out_ok = 0;
    return OTA_GATE_FAIL;
}
#endif

/* ---- Other TBYB Gate Probes ----------------------------------------------- */

static bool eth_uplink_ready(void) {
    LOCK_TCPIP_CORE();
    struct netif *n = eth_uplink_netif();
    bool ok = n && netif_is_up(n) && netif_is_link_up(n) &&
              !ip4_addr_isany_val(*netif_ip4_addr(n));
    UNLOCK_TCPIP_CORE();
    return ok;
}

static ota_gate_state_t e_probe_uplink(void *ctx, const char *iface) {
    (void)ctx;
    if (!iface || !iface[0] || strcmp(iface, "any") == 0) {
        if (wifi_has_addr()) return OTA_GATE_PASS;
        if (eth_uplink_ready()) return OTA_GATE_PASS;
#if CONFIG_BTGW_WIREGUARD
        if (wg_is_confirmed() || wg_is_connected()) return OTA_GATE_PASS;
#endif
        return OTA_GATE_PROBING;
    }
    if (strcmp(iface, "wifi") == 0) {
        return wifi_has_addr() ? OTA_GATE_PASS : OTA_GATE_PROBING;
    }
    if (strcmp(iface, "eth") == 0) {
        return eth_uplink_ready() ? OTA_GATE_PASS : OTA_GATE_PROBING;
    }
    if (strcmp(iface, "wireguard") == 0) {
#if CONFIG_BTGW_WIREGUARD
        return (wg_is_confirmed() || wg_is_connected()) ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
        return OTA_GATE_FAIL;
#endif
    }
    if (strcmp(iface, "usb_ncm") == 0) {
        return OTA_GATE_FAIL;
    }
    return OTA_GATE_PROBING;
}

static ota_gate_state_t e_probe_ble_ready(void *ctx) {
    (void)ctx;
#if CONFIG_C5_BLE
    char addr[18];
    return ble_state(addr) ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
    return OTA_GATE_PASS;
#endif
}

static ota_gate_state_t e_probe_c6_ready(void *ctx) {
    (void)ctx;
    return OTA_GATE_PASS;
}

static ota_gate_state_t e_probe_pipe_client(void *ctx, const char *transport) {
    (void)ctx;
    (void)transport;
    return http_api_client_count() > 0 ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

/* ---- Bootloader / TBYB slot hooks ----------------------------------------- */

static bool e_buy_pending(void *ctx) {
    (void)ctx;
    return img_mgmt_pending_verify();
}

static int e_buy(void *ctx) {
    (void)ctx;
    return img_mgmt_confirm();
}

static int e_slot_active(void *ctx) {
    (void)ctx;
    return img_mgmt_running_slot();
}

static void reboot_timer_cb(void *arg) {
    bool is_rollback = (arg != NULL);
    if (is_rollback) {
        img_mgmt_rollback_and_reboot();
    } else {
        esp_restart();
    }
}

static void e_reboot(void *ctx, bool flash_update_other) {
    (void)ctx;
    const esp_timer_create_args_t args = {
        .callback = reboot_timer_cb,
        .arg      = flash_update_other ? NULL : (void *)1,
        .name     = "ota_tbyb_rst",
    };
    esp_timer_handle_t t = NULL;
    if (esp_timer_create(&args, &t) == ESP_OK && esp_timer_start_once(t, 250 * 1000) == ESP_OK) {
        return;
    }
    reboot_timer_cb(flash_update_other ? NULL : (void *)1);
}

/* ---- Cooperative PEX install / uninstall post-confirm hooks --------------- */

static struct {
    bool           active;
    bool           is_sd;
    char           name[32];
    char           src_path[OTA_PKG_PATH_MAX];
    uint32_t       tar_off;
    void          *fh;
    pex_install_t *sess;
    uint32_t       done;
    uint32_t       total;
} s_pex_step;

static void emit_pex_changed(const char *reason, const char *name) {
    char buf[96];
    if (name && name[0]) {
        snprintf(buf, sizeof buf, "{\"reason\":\"%s\",\"name\":\"%.32s\"}", reason, name);
    } else {
        snprintf(buf, sizeof buf, "{\"reason\":\"%s\"}", reason);
    }
    http_api_emit("pex.changed", buf);
}

static void pex_step_cleanup(bool abort_sess) {
    if (s_pex_step.fh) {
        e_fs_close(NULL, s_pex_step.fh, false);
        s_pex_step.fh = NULL;
    }
    if (s_pex_step.sess) {
        if (abort_sess) {
            pex_host_lock();
            pex_install_abort(s_pex_step.sess);
            pex_host_unlock();
        }
        s_pex_step.sess = NULL;
    }
    s_pex_step.active = false;
}

static int e_pex_install_step(void *ctx, const char *name, const char *src_path,
                              bool is_sd, uint32_t tar_off, uint32_t size,
                              bool start_after, bool autostart,
                              bool *done_out, uint32_t *bytes_done_out) {
    (void)ctx;
    (void)autostart;
    if (done_out) *done_out = false;
    if (bytes_done_out) *bytes_done_out = 0;

    if (!s_pex_step.active) {
        void *fh = NULL;
        size_t fsz = size;
        if (is_sd) {
#if !CONFIG_BTGW_SD_SPI
            return -1;
#else
            if (!sd_c5_mounted() || size == 0) return -1;
#endif
        } else {
            fh = e_fs_open_read(NULL, src_path, &fsz);
            if (!fh) return -1;
        }

        pex_host_lock();
        pex_mod_t *m = pex_find(name);
        if (m) {
            (void)pex_stop(m);
            (void)pex_unload(m);
        }
        pex_install_t *sess = pex_install_begin(0);
        pex_host_unlock();
        if (!sess) {
            if (fh) e_fs_close(NULL, fh, false);
            return -1;
        }
        memset(&s_pex_step, 0, sizeof s_pex_step);
        s_pex_step.active = true;
        s_pex_step.is_sd = is_sd;
        s_pex_step.tar_off = tar_off;
        snprintf(s_pex_step.name, sizeof s_pex_step.name, "%s", name ? name : "");
        snprintf(s_pex_step.src_path, sizeof s_pex_step.src_path, "%s", src_path ? src_path : "");
        s_pex_step.fh = fh;
        s_pex_step.sess = sess;
        s_pex_step.total = size ? size : (uint32_t)fsz;
        return 0; /* Yield before programming first sector */
    }

    /* Feed <= 1 flash sector (4096 B) per cooperative tick */
    uint8_t buf[512];
    uint32_t fed = 0;
    while (fed < 4096u) {
        int r = 0;
        if (s_pex_step.is_sd) {
#if CONFIG_BTGW_SD_SPI
            uint32_t rem = (s_pex_step.total > s_pex_step.done)
                               ? (s_pex_step.total - s_pex_step.done) : 0u;
            if (rem > 0) {
                size_t want = rem < sizeof buf ? rem : sizeof buf;
                r = e_sd_read_at(NULL, s_pex_step.src_path,
                                 s_pex_step.tar_off + s_pex_step.done, buf, want);
            }
#else
            r = -1;
#endif
        } else {
            r = e_fs_read(NULL, s_pex_step.fh, buf, sizeof buf);
        }
        if (r < 0) {
            pex_step_cleanup(true);
            return -1;
        }
        if (r == 0) {
            pex_host_lock();
            int slot = pex_install_end(s_pex_step.sess);
            s_pex_step.sess = NULL;
            if (slot >= 0 && start_after) {
                pex_load_opts_t opt = { .name = s_pex_step.name };
                pex_mod_t *nm = pex_load_installed(s_pex_step.name, &opt, NULL);
                if (nm) (void)pex_start(nm, NULL);
            }
            pex_host_unlock();
            uint32_t done_bytes = s_pex_step.done;
            pex_step_cleanup(false);
            if (slot < 0) return -1;
            emit_pex_changed("install", name);
            if (done_out) *done_out = true;
            if (bytes_done_out) *bytes_done_out = done_bytes;
            return 0;
        }
        pex_host_lock();
        int wrc = pex_install_write(s_pex_step.sess, buf, (uint32_t)r);
        pex_host_unlock();
        if (wrc != PEX_OK && wrc != PEX_DONE) {
            pex_step_cleanup(true);
            return -1;
        }
        s_pex_step.done += (uint32_t)r;
        fed += (uint32_t)r;
    }
    if (bytes_done_out) *bytes_done_out = s_pex_step.done;
    return 0;
}

static int e_pex_uninstall(void *ctx, const char *name) {
    (void)ctx;
    pex_host_lock();
    pex_mod_t *m = pex_find(name);
    if (m) {
        (void)pex_stop(m);
        (void)pex_unload(m);
    }
    int rc = pex_uninstall(name);
    pex_host_unlock();
    if (rc == PEX_OK) emit_pex_changed("uninstall", name);
    return rc == PEX_OK ? 0 : -1;
}

/* ---- Module state (transient heap for ota_pkg_t & ota_tbyb_t) ------------- */

static ota_pkg_t          *s_pkg;
static ota_tbyb_t         *s_tbyb;
static ota_pkg_last_info_t s_last;

static void fill_tbyb_io(ota_tbyb_io_t *io) {
    memset(io, 0, sizeof *io);
    io->fs_open_read      = e_fs_open_read;
    io->fs_read           = e_fs_read;
    io->fs_read_at        = e_fs_read_at;
    io->fs_open_write     = e_fs_open_write;
    io->fs_write          = e_fs_write;
    io->fs_close          = e_fs_close;
    io->fs_replace        = e_fs_replace;
    io->fs_remove         = e_fs_remove;
    io->fs_mkdir          = e_fs_mkdir;
    io->fs_stat           = e_fs_stat;
#if CONFIG_BTGW_SD_SPI
    io->sd_read_at        = e_sd_read_at;
#endif
    io->buy_pending       = e_buy_pending;
    io->buy               = e_buy;
    io->slot_active       = e_slot_active;
    io->reboot            = e_reboot;
    io->probe_uplink      = e_probe_uplink;
    io->probe_icmp_ping   = e_probe_icmp;
    io->probe_ble_ready   = e_probe_ble_ready;
    io->probe_c6_ready    = e_probe_c6_ready;
    io->probe_pipe_client = e_probe_pipe_client;
    io->pex_install_step  = e_pex_install_step;
    io->pex_uninstall     = e_pex_uninstall;
    io->emit_event        = e_emit_event;
}

/* ---- Public API ----------------------------------------------------------- */

void ota_pkg_esp_boot_recover(void) {
    if (!fs_mounted()) return;
    size_t sz = 0;
    if (!fs_stat("ota/state.json", &sz)) return;
    ota_tbyb_io_t io;
    fill_tbyb_io(&io);
    int rc = ota_tbyb_boot_recover(&io);
    if (rc > 0) {
        ESP_LOGW(TAG, "recovered from failed TBYB trial; configs restored");
    }
}

void ota_pkg_esp_init(void) {
    if (!fs_mounted()) return;
    size_t sz = 0;
    if (!fs_stat("ota/state.json", &sz)) return;
    pkg_lock();
    if (s_tbyb) {
        pkg_unlock();
        return;
    }
    s_tbyb = (ota_tbyb_t *)calloc(1, sizeof *s_tbyb);
    if (!s_tbyb) {
        ESP_LOGW(TAG, "no RAM for ota_tbyb_t (%u B)", (unsigned)sizeof *s_tbyb);
        pkg_unlock();
        return;
    }
    ota_tbyb_io_t io;
    fill_tbyb_io(&io);
    if (ota_tbyb_init(s_tbyb, &io, now_ms_esp()) != OTA_TBYB_OK || !ota_tbyb_active(s_tbyb)) {
        free(s_tbyb);
        s_tbyb = NULL;
    }
    pkg_unlock();
}

void ota_pkg_esp_poll(uint32_t now_ms) {
    if (!s_tbyb) return;
    pkg_lock();
    if (!s_tbyb) {
        pkg_unlock();
        return;
    }
    ota_tbyb_poll(s_tbyb, now_ms);
    if (!ota_tbyb_active(s_tbyb)) {
        ping_reset();
        pex_step_cleanup(true);
        free(s_tbyb);
        s_tbyb = NULL;
    }
    pkg_unlock();
}

static void capture_last_err(void) {
    if (!s_pkg) return;
    s_last.err_code = s_pkg->err_code;
    snprintf(s_last.pkg_id, sizeof s_last.pkg_id, "%s", s_pkg->manifest.pkg_id);
    snprintf(s_last.err_msg, sizeof s_last.err_msg, "%s", s_pkg->err_msg);
    snprintf(s_last.fail_step_id, sizeof s_last.fail_step_id, "%s", s_pkg->fail_step_id);
    snprintf(s_last.fail_dst, sizeof s_last.fail_dst, "%s", s_pkg->fail_dst);
    s_last.verified_count = s_pkg->verified_count;
    s_last.mode = s_pkg->opts.mode;
}

void ota_pkg_esp_clear_last_info(void) {
    pkg_lock();
    memset(&s_last, 0, sizeof s_last);
    pkg_unlock();
}

int ota_pkg_esp_stream_begin(const ota_pkg_fw_hooks_t *fw, bool allow_unsigned,
                             bool arm_def, bool reboot_def) {
    pkg_lock();
    if (s_pkg) {
        ota_pkg_abort(s_pkg);
        free(s_pkg);
        s_pkg = NULL;
    }
    memset(&s_last, 0, sizeof s_last);
    s_pkg = (ota_pkg_t *)calloc(1, sizeof *s_pkg);
    if (!s_pkg) {
        s_last.err_code = OTA_PKG_ERR_NOSPC;
        snprintf(s_last.err_msg, sizeof s_last.err_msg, "out of RAM");
        pkg_unlock();
        return OTA_PKG_ERR_NOSPC;
    }

    ota_pkg_io_t io;
    memset(&io, 0, sizeof io);
    io.ctx           = fw ? fw->ctx : NULL;
    io.fs_open_read  = e_fs_open_read;
    io.fs_read       = e_fs_read;
    io.fs_open_write = e_fs_open_write;
    io.fs_write      = e_fs_write;
    io.fs_close      = e_fs_close;
    io.fs_replace    = e_fs_replace;
    io.fs_remove     = e_fs_remove;
    io.fs_mkdir      = e_fs_mkdir;
    io.fs_stat       = e_fs_stat;
    io.fs_free_bytes = e_fs_free_bytes;
#if CONFIG_BTGW_SD_SPI
    io.sd_read_at    = e_sd_read_at;
    io.sd_free_bytes = e_sd_free_bytes;
#endif
    if (fw) {
        io.fw_begin          = fw->fw_begin;
        io.fw_write          = fw->fw_write;
        io.fw_finish         = fw->fw_finish;
        io.fw_abort          = fw->fw_abort;
        io.running_fw_sha256 = fw->running_fw_sha256;
    }
    io.ecdsa_verify = e_ecdsa_verify;
    io.on_event     = e_emit_event;

    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    opts.mode                 = OTA_PKG_MODE_STREAM;
    opts.allow_unsigned       = allow_unsigned;
    opts.dev_unsigned_enabled = (CONFIG_PEX_ALLOW_UNSIGNED != 0);
    opts.arm_default          = arm_def;
    opts.reboot_default       = reboot_def;
    opts.board                = BTGW_BOARD;
    opts.arch                 = BTGW_BOARD;
    opts.pex_arch             = BTGW_PEX_ARCH;
    const esp_app_desc_t *desc = esp_app_get_description();
    opts.fw_version           = (desc && desc->version[0]) ? desc->version : NULL;
    int me = img_mgmt_running_slot();
    opts.active_slot          = (int8_t)me;
    opts.target_slot          = (int8_t)(me >= 0 ? (me ^ 1) : -1);

    int rc = ota_pkg_init(s_pkg, &io, &opts);
    if (rc != OTA_PKG_OK) {
        s_last.err_code = rc;
        snprintf(s_last.err_msg, sizeof s_last.err_msg, "%s", s_pkg->err_msg);
        free(s_pkg);
        s_pkg = NULL;
    }
    pkg_unlock();
    return rc;
}

int ota_pkg_esp_stream_feed(const uint8_t *data, size_t len) {
    pkg_lock();
    if (!s_pkg) {
        pkg_unlock();
        return OTA_PKG_ERR_ARG;
    }
    int rc = ota_pkg_feed(s_pkg, data, len);
    if (rc != OTA_PKG_OK) capture_last_err();
    pkg_unlock();
    return rc;
}

int ota_pkg_esp_stream_finish(ota_pkg_result_t *out_res) {
    pkg_lock();
    if (!s_pkg) {
        pkg_unlock();
        return OTA_PKG_ERR_ARG;
    }
    ota_pkg_result_t res;
    memset(&res, 0, sizeof res);
    int rc = ota_pkg_finish(s_pkg, &res);
    capture_last_err();
    if (rc == OTA_PKG_OK) {
        s_last.err_code = 0;
        snprintf(s_last.pkg_id, sizeof s_last.pkg_id, "%s", res.pkg_id);
        s_last.verified_count = res.verified_count;
        s_last.has_fw_flash = res.has_fw_flash;
        s_last.arm = res.arm;
        s_last.reboot = res.reboot;
        s_last.needs_tbyb = res.needs_tbyb;
        s_last.mode = res.mode;
        if (out_res) *out_res = res;
    }
    free(s_pkg);
    s_pkg = NULL;
    pkg_unlock();

    /* For non-FW packages (configs/assets/PEX only), start post-confirm /
     * config-trial execution immediately via ota_pkg_esp_init(). */
    if (rc == OTA_PKG_OK && !res.has_fw_flash && (res.has_post_confirm || res.needs_tbyb)) {
        ota_pkg_esp_init();
    }
    return rc;
}

void ota_pkg_esp_stream_abort(void) {
    pkg_lock();
    if (s_pkg) {
        capture_last_err();
        ota_pkg_abort(s_pkg);
        free(s_pkg);
        s_pkg = NULL;
    }
    pkg_unlock();
}

bool ota_pkg_esp_tbyb_active(void) {
    pkg_lock();
    bool act = s_tbyb && ota_tbyb_active(s_tbyb);
    pkg_unlock();
    return act;
}

bool ota_pkg_esp_busy(void) {
    pkg_lock();
    bool b = (s_pkg != NULL) || (s_tbyb && ota_tbyb_active(s_tbyb));
    pkg_unlock();
    return b;
}

int ota_pkg_esp_confirm(const char *channel) {
    pkg_lock();
    if (!s_tbyb || !ota_tbyb_active(s_tbyb)) {
        pkg_unlock();
        return OTA_TBYB_ERR_NOT_ACTIVE;
    }
    int rc = ota_tbyb_confirm(s_tbyb, channel ? channel : "pipe");
    pkg_unlock();
    return rc;
}

int ota_pkg_esp_abort(const char *reason) {
    pkg_lock();
    if (s_pkg) {
        capture_last_err();
        ota_pkg_abort(s_pkg);
        free(s_pkg);
        s_pkg = NULL;
    }
    if (!s_tbyb || !ota_tbyb_active(s_tbyb)) {
        pkg_unlock();
        return 0;
    }
    int rc = ota_tbyb_abort(s_tbyb, reason ? reason : "aborted", now_ms_esp());
    pkg_unlock();
    return rc;
}

size_t ota_pkg_esp_status_json(char *dst, size_t cap) {
    if (!dst || cap < 3) return 0;
    pkg_lock();
    size_t n = 0;
    if (s_tbyb) {
        n = ota_tbyb_status_json(s_tbyb, now_ms_esp(), dst, cap);
    } else if (s_pkg) {
        int r = snprintf(dst, cap,
                         "{\"active\":true,\"pkg_id\":\"%s\",\"phase\":\"%s\",\"verified_files\":%lu}",
                         s_pkg->manifest.pkg_id, ota_phase_name(s_pkg->phase),
                         (unsigned long)s_pkg->verified_count);
        n = r > 0 ? (size_t)r : 0;
    } else {
        int r = snprintf(dst, cap, "{\"active\":false,\"phase\":\"idle\"}");
        n = r > 0 ? (size_t)r : 0;
    }
    pkg_unlock();
    return n;
}

void ota_pkg_esp_last_info(ota_pkg_last_info_t *out) {
    if (!out) return;
    pkg_lock();
    *out = s_last;
    pkg_unlock();
}
