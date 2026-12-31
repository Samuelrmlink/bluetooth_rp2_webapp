/*
 * RP2350 / RP2040 platform adapter for BTGW-OTA v1 (.ota.tar) and Self-TBYB.
 */
#include "ota/ota_pkg_pico.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "autoconf.h"
#include "pico/time.h"

#include "api/api.h"
#include "api/ops.h"
#include "bt/bt.h"
#if CONFIG_BT_PERIPHERAL
#include "bt/le/peripheral.h"
#endif
#include "fs/fs.h"
#if CONFIG_PSRAM
#include "mem/psram.h"
#endif
#if CONFIG_NET_WIFI
#include "net/wifi.h"
#endif
#if CONFIG_NET_WIREGUARD
#include "net/wg.h"
#endif
#if CONFIG_NET_ETH_W5500
#include "net/eth_w5500.h"
#endif
#if CONFIG_NET_HTTP_SERVER
#include "net/http.h"
#endif
#if CONFIG_RADIO_ESP_C6
#include "net/esp_c6_spi.h"
#endif
#if CONFIG_PEX
#include "pex/pex_gw.h"
#include "pex_rt.h"
#endif
#if CONFIG_SD
#include "sd/sd_api.h"
#endif

#include "ota/ota_seq.h"
#include "ota/ota_slot.h"
#include "ota/ota_stream.h"
#include "ota/ota_tbyb.h"

#if CONFIG_NET_WIFI || CONFIG_NET_ETH_W5500 || CONFIG_NET_USB_NCM || CONFIG_NET_WIREGUARD
#include "lwip/inet_chksum.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/prot/icmp.h"
#include "lwip/prot/ip4.h"
#include "lwip/raw.h"
#define OTA_PICO_HAVE_LWIP 1
#else
#define OTA_PICO_HAVE_LWIP 0
#endif

#ifndef CONFIG_PEX_ALLOW_UNSIGNED
#define CONFIG_PEX_ALLOW_UNSIGNED 0
#endif

/* ---- Transient memory allocator (0 B permanent static BSS) ---------------- */

typedef struct {
    uint8_t where; /* 1=psram, 2=heap, 3=pex */
} ota_alloc_hdr_t;

static void *ota_buf_alloc(size_t sz, uint8_t *where_out) {
    *where_out = 0;
#if CONFIG_PSRAM
    {
        void *p = psram_alloc(sz, (void *)ota_buf_alloc);
        if (p) {
            memset(p, 0, sz);
            *where_out = 1;
            return p;
        }
    }
#endif
    void *p = calloc(1, sz);
    if (p) {
        *where_out = 2;
        return p;
    }
#if CONFIG_PEX
    if (pex_gw_ensure()) {
        p = pex_alloc_host(sz);
        if (p) {
            memset(p, 0, sz);
            *where_out = 3;
            return p;
        }
    }
#endif
    return NULL;
}

static void ota_buf_free(void *p, uint8_t where) {
    if (!p) return;
#if CONFIG_PSRAM
    if (where == 1) {
        psram_free(p);
        return;
    }
#endif
    if (where == 2) {
        free(p);
        return;
    }
#if CONFIG_PEX
    if (where == 3) {
        pex_free(p);
        return;
    }
#endif
}

/* ---- LittleFS handle wrapper for ota_pkg_io_t / ota_tbyb_io_t ------------- */

typedef struct {
    int     fh;
    bool    is_write;
    uint8_t mem_where;
    void   *mem;
} pico_fs_h_t;

static void *p_fs_open_read(void *ctx, const char *path, size_t *out_size) {
    (void)ctx;
    size_t sz = 0;
    if (!fs_stat(path, &sz)) return NULL;
    uint8_t hw = 0, mw = 0;
    pico_fs_h_t *h = (pico_fs_h_t *)ota_buf_alloc(sizeof *h, &hw);
    if (!h) return NULL;
    size_t fmsz = fs_file_mem();
    void *mem = ota_buf_alloc(fmsz, &mw);
    if (!mem) {
        ota_buf_free(h, hw);
        return NULL;
    }
    int fd = fs_fopen(path, FS_O_READ, mem);
    if (fd < 0) {
        ota_buf_free(mem, mw);
        ota_buf_free(h, hw);
        return NULL;
    }
    h->fh = fd;
    h->is_write = false;
    h->mem_where = (uint8_t)((hw << 4) | (mw & 0x0Fu));
    h->mem = mem;
    if (out_size) *out_size = sz;
    return h;
}

static int p_fs_read(void *ctx, void *handle, uint8_t *buf, size_t len) {
    (void)ctx;
    pico_fs_h_t *h = (pico_fs_h_t *)handle;
    if (!h) return -1;
    return fs_fread(h->fh, buf, len);
}

static int p_fs_read_at(void *ctx, const char *path, uint32_t off, uint8_t *buf, size_t len) {
    size_t sz = 0;
    void *fh = p_fs_open_read(ctx, path, &sz);
    if (!fh) return -1;
    pico_fs_h_t *h = (pico_fs_h_t *)fh;
    int rc = fs_fseek(h->fh, off);
    int got = (rc == 0) ? fs_fread(h->fh, buf, len) : -1;
    uint8_t hw = (uint8_t)(h->mem_where >> 4);
    uint8_t mw = (uint8_t)(h->mem_where & 0x0Fu);
    (void)fs_fclose(h->fh);
    ota_buf_free(h->mem, mw);
    ota_buf_free(h, hw);
    return got;
}

static void *p_fs_open_write(void *ctx, const char *path) {
    (void)ctx;
    uint8_t hw = 0, mw = 0;
    pico_fs_h_t *h = (pico_fs_h_t *)ota_buf_alloc(sizeof *h, &hw);
    if (!h) return NULL;
    size_t fmsz = fs_file_mem();
    void *mem = ota_buf_alloc(fmsz, &mw);
    if (!mem) {
        ota_buf_free(h, hw);
        return NULL;
    }
    int fd = fs_fopen(path, FS_O_WRITE, mem);
    if (fd < 0) {
        ota_buf_free(mem, mw);
        ota_buf_free(h, hw);
        return NULL;
    }
    h->fh = fd;
    h->is_write = true;
    h->mem_where = (uint8_t)((hw << 4) | (mw & 0x0Fu));
    h->mem = mem;
    return h;
}

static int p_fs_write(void *ctx, void *handle, const uint8_t *data, size_t len) {
    (void)ctx;
    pico_fs_h_t *h = (pico_fs_h_t *)handle;
    if (!h) return -1;
    int w = fs_fwrite(h->fh, data, len);
    return w < 0 ? w : (int)w;
}

static int p_fs_close(void *ctx, void *handle, bool abort_write) {
    (void)ctx;
    (void)abort_write;
    pico_fs_h_t *h = (pico_fs_h_t *)handle;
    if (!h) return 0;
    int rc = fs_fclose(h->fh);
    uint8_t hw = (uint8_t)(h->mem_where >> 4);
    uint8_t mw = (uint8_t)(h->mem_where & 0x0Fu);
    ota_buf_free(h->mem, mw);
    ota_buf_free(h, hw);
    return rc;
}

static int p_fs_replace(void *ctx, const char *src, const char *dst) {
    (void)ctx;
    return fs_replace(src, dst);
}

static int p_fs_remove(void *ctx, const char *path) {
    (void)ctx;
    return fs_delete(path);
}

static int p_fs_mkdir(void *ctx, const char *path) {
    (void)ctx;
    return fs_mkdir(path);
}

static int p_fs_stat(void *ctx, const char *path, size_t *out_size) {
    (void)ctx;
    size_t sz = 0;
    if (!fs_stat(path, &sz)) return -1;
    if (out_size) *out_size = sz;
    return 0;
}

static uint32_t p_fs_free_bytes(void *ctx) {
    (void)ctx;
    uint32_t used = 0, total = 0;
    if (!fs_usage(&used, &total) || used >= total) return 0;
    return total - used;
}

/* ---- Pipe Protocol event emitter ------------------------------------------ */

static void p_emit_event(void *ctx, const char *ev_name, const char *json_payload) {
    (void)ctx;
    if (ev_name && json_payload) {
        api_emit(ev_name, json_payload);
    }
}

/* ---- LWIP non-blocking ICMP Echo probe for TBYB icmp_ping gate ------------ */

#if OTA_PICO_HAVE_LWIP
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
    return 0; /* don't consume; let other raw PCBs inspect if needed */
}

static void ping_reset(void) {
    if (s_ping.pcb) {
        raw_remove(s_ping.pcb);
        s_ping.pcb = NULL;
    }
    memset(&s_ping, 0, sizeof s_ping);
}

static ota_gate_state_t p_probe_icmp(void *ctx, const char *host, uint16_t count,
                                     uint16_t interval_ms, uint32_t now_ms, uint16_t *out_ok) {
    (void)ctx;
    if (!host || !host[0]) return OTA_GATE_FAIL;
    if (count == 0) count = 2;
    if (interval_ms < 250) interval_ms = 2000;

    if (strcmp(s_ping.host, host) != 0) {
        ping_reset();
        if (!ip4addr_aton(host, &s_ping.target)) return OTA_GATE_FAIL;
        snprintf(s_ping.host, sizeof s_ping.host, "%s", host);
        s_ping.pcb = raw_new(IP_PROTO_ICMP);
        if (!s_ping.pcb) return OTA_GATE_PROBING;
        raw_recv(s_ping.pcb, ping_recv_cb, NULL);
        raw_bind(s_ping.pcb, IP_ADDR_ANY);
    }

    if (out_ok) *out_ok = s_ping.ok_count;
    if (s_ping.ok_count >= count) return OTA_GATE_PASS;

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
    return OTA_GATE_PROBING;
}
#else
static void ping_reset(void) {}
static ota_gate_state_t p_probe_icmp(void *ctx, const char *host, uint16_t count,
                                     uint16_t interval_ms, uint32_t now_ms, uint16_t *out_ok) {
    (void)ctx; (void)host; (void)count; (void)interval_ms; (void)now_ms;
    if (out_ok) *out_ok = 0;
    return OTA_GATE_FAIL;
}
#endif

/* ---- Other TBYB Gate Probes ----------------------------------------------- */

static ota_gate_state_t p_probe_uplink(void *ctx, const char *iface) {
    (void)ctx;
    if (!iface || !iface[0] || strcmp(iface, "any") == 0) {
#if CONFIG_NET_WIFI
        if (wifi_is_up()) return OTA_GATE_PASS;
#endif
#if CONFIG_NET_WIREGUARD
        if (wg_is_confirmed() || wg_is_connected()) return OTA_GATE_PASS;
#endif
#if CONFIG_NET_ETH_W5500
        if (eth_uplink_netif() != NULL) return OTA_GATE_PASS;
#endif
        return OTA_GATE_PROBING;
    }
    if (strcmp(iface, "wifi") == 0) {
#if CONFIG_NET_WIFI
        return wifi_is_up() ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
        return OTA_GATE_FAIL;
#endif
    }
    if (strcmp(iface, "wireguard") == 0) {
#if CONFIG_NET_WIREGUARD
        return (wg_is_confirmed() || wg_is_connected()) ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
        return OTA_GATE_FAIL;
#endif
    }
    if (strcmp(iface, "eth") == 0) {
#if CONFIG_NET_ETH_W5500
        return eth_uplink_netif() ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
        return OTA_GATE_FAIL;
#endif
    }
    if (strcmp(iface, "usb_ncm") == 0) {
#if CONFIG_NET_USB_NCM
        return OTA_GATE_PASS;
#else
        return OTA_GATE_FAIL;
#endif
    }
    return OTA_GATE_PROBING;
}

static ota_gate_state_t p_probe_ble_ready(void *ctx) {
    (void)ctx;
#if CONFIG_BT_LE
    if (!bt_ready()) return OTA_GATE_PROBING;
#if CONFIG_BT_PERIPHERAL
    return bt_adv_is_active() ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
    return OTA_GATE_PASS;
#endif
#else
    return OTA_GATE_PASS;
#endif
}

static ota_gate_state_t p_probe_c6_ready(void *ctx) {
    (void)ctx;
#if CONFIG_RADIO_ESP_C6
    return esp_c6_spi_is_healthy() ? OTA_GATE_PASS : OTA_GATE_PROBING;
#else
    return OTA_GATE_PASS;
#endif
}

static ota_gate_state_t p_probe_pipe_client(void *ctx, const char *transport) {
    (void)ctx; (void)transport;
    return http_client_count() > 0 ? OTA_GATE_PASS : OTA_GATE_PROBING;
}

/* ---- Boot ROM / TBYB hooks ------------------------------------------------ */

static bool p_buy_pending(void *ctx) {
    (void)ctx;
    return ota_buy_pending();
}

static int p_buy(void *ctx) {
    (void)ctx;
    return ota_buy();
}

static int p_slot_active(void *ctx) {
    (void)ctx;
    return ota_slot_active();
}

static void p_reboot(void *ctx, bool flash_update_other) {
    (void)ctx;
    if (!flash_update_other) {
        ota_reboot(false);
    } else {
        smp_os_schedule_reboot(250u);
    }
}

/* ---- Cooperative PEX install / uninstall post-confirm hooks --------------- */

#if CONFIG_PEX
static struct {
    bool           active;
    char           name[32];
    char           src_path[OTA_PKG_PATH_MAX];
    void          *fh;
    pex_install_t *sess;
    uint32_t       done;
    uint32_t       total;
} s_pex_step;

static void pex_step_cleanup(bool abort_sess) {
    if (s_pex_step.fh) {
        p_fs_close(NULL, s_pex_step.fh, false);
        s_pex_step.fh = NULL;
    }
    if (s_pex_step.sess) {
        if (abort_sess) pex_install_abort(s_pex_step.sess);
        s_pex_step.sess = NULL;
    }
    s_pex_step.active = false;
}

static int p_pex_install_step(void *ctx, const char *name, const char *src_path,
                              bool is_sd, uint32_t tar_off, uint32_t size,
                              bool start_after, bool autostart,
                              bool *done_out, uint32_t *bytes_done_out) {
    (void)ctx; (void)tar_off; (void)autostart;
    if (done_out) *done_out = false;
    if (bytes_done_out) *bytes_done_out = 0;
    if (is_sd) return -1; /* Mode A SD PEX uses sd_read_at when added */
    if (!pex_gw_ensure()) return -1;

    if (!s_pex_step.active) {
        /* Stop & unload existing running copy first */
        pex_mod_t *m = pex_find(name);
        if (m) {
            (void)pex_stop(m);
            (void)pex_unload(m);
        }
        size_t fsz = 0;
        void *fh = p_fs_open_read(NULL, src_path, &fsz);
        if (!fh) return -1;
        pex_install_t *sess = pex_install_begin(0);
        if (!sess) {
            p_fs_close(NULL, fh, false);
            return -1;
        }
        memset(&s_pex_step, 0, sizeof s_pex_step);
        s_pex_step.active = true;
        snprintf(s_pex_step.name, sizeof s_pex_step.name, "%s", name ? name : "");
        snprintf(s_pex_step.src_path, sizeof s_pex_step.src_path, "%s", src_path);
        s_pex_step.fh = fh;
        s_pex_step.sess = sess;
        s_pex_step.total = size ? size : (uint32_t)fsz;
        return 0; /* Yield before programming first sector */
    }

    /* Feed <= 1 flash sector (4096 B) per cooperative tick */
    uint8_t buf[512];
    uint32_t fed = 0;
    while (fed < 4096u) {
        int r = p_fs_read(NULL, s_pex_step.fh, buf, sizeof buf);
        if (r < 0) {
            pex_step_cleanup(true);
            return -1;
        }
        if (r == 0) {
            int slot = pex_install_end(s_pex_step.sess);
            s_pex_step.sess = NULL;
            pex_step_cleanup(false);
            if (slot < 0) return -1;
            pex_gw_emit_changed("install", name);
            if (start_after) {
                pex_mod_t *nm = pex_load_installed(name, NULL, NULL);
                if (nm) (void)pex_start(nm, NULL);
            }
            if (done_out) *done_out = true;
            if (bytes_done_out) *bytes_done_out = s_pex_step.done;
            return 0;
        }
        int wrc = pex_install_write(s_pex_step.sess, buf, (size_t)r);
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

static int p_pex_uninstall(void *ctx, const char *name) {
    (void)ctx;
    if (!pex_gw_ensure()) return -1;
    pex_mod_t *m = pex_find(name);
    if (m) {
        (void)pex_stop(m);
        (void)pex_unload(m);
    }
    int rc = pex_uninstall(name);
    if (rc == PEX_OK) pex_gw_emit_changed("uninstall", name);
    return rc == PEX_OK ? 0 : -1;
}
#endif

static void p_launch_coproc(void *ctx) {
    (void)ctx;
    ota_seq_on_confirmed();
}

static void p_discard_coproc(void *ctx) {
    (void)ctx;
    ota_seq_discard_pending();
}

#if CONFIG_RADIO_ESP_C6 && CONFIG_PEX
static struct {
    uint32_t            last_poll_ms;
    uint32_t            op_start_ms;
    bool                seen_active;
    bool                in_rollback;
    ota_coproc_status_t last_status;
    uint8_t             last_pct;
    char                last_err[64];
} s_coproc;

static int p_coproc_flash_start(void *ctx, ota_coproc_target_t target, bool hold_confirm) {
    (void)ctx;
    if (target != OTA_COPROC_ESP32C6) return -1;
    if (!pex_gw_ensure()) return -1;

    uint32_t now = to_ms_since_boot(get_absolute_time());
    memset(&s_coproc, 0, sizeof s_coproc);
    s_coproc.op_start_ms = now;
    s_coproc.last_status = OTA_COPROC_RUNNING;

    char cfg[128];
    snprintf(cfg, sizeof cfg,
             "{\"auto_check\":true,\"auto_stop\":false,\"hold_confirm\":%s,\"boot_delay_ms\":0}",
             hold_confirm ? "true" : "false");
    int rc = pex_gw_launch_one("esp_flasher", NULL, cfg);
    if (rc == 1) {
        /* Already running: trigger a managed check with hold_confirm */
        char req[64];
        char reply[128];
        snprintf(req, sizeof req, "{\"hold_confirm\":%s}", hold_confirm ? "true" : "false");
        int brc = pex_bus_call("esp_flasher.check", req, reply, sizeof reply);
        if (brc < 0) {
            /* If already actively flashing/testing, treat as running */
            char st_reply[320];
            if (pex_bus_call("esp_flasher.status", "{}", st_reply, sizeof st_reply) >= 0) {
                char st[24] = "";
                if (api_json_str(st_reply, "state", st, sizeof st) &&
                    (strcmp(st, "flashing") == 0 || strcmp(st, "testing") == 0)) {
                    s_coproc.seen_active = true;
                    return 0;
                }
            }
            return -1;
        }
        return 0;
    }
    return (rc == 0) ? 0 : -1;
}

static ota_coproc_status_t p_coproc_poll(void *ctx, ota_coproc_target_t target,
                                         uint8_t *pct_out, char *err_out, size_t err_cap) {
    (void)ctx;
    if (target != OTA_COPROC_ESP32C6) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "unsupported coproc target");
        return OTA_COPROC_FAILED;
    }

    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (s_coproc.last_poll_ms != 0u && (uint32_t)(now - s_coproc.last_poll_ms) < 200u) {
        if (pct_out) *pct_out = s_coproc.last_pct;
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "%s", s_coproc.last_err);
        return s_coproc.last_status;
    }
    s_coproc.last_poll_ms = now ? now : 1u;

    char reply[384];
    int rc = pex_bus_call("esp_flasher.status", "{}", reply, sizeof reply);
    if (rc < 0) {
        if ((uint32_t)(now - s_coproc.op_start_ms) < 5000u) {
            s_coproc.last_status = OTA_COPROC_RUNNING;
        } else {
            snprintf(s_coproc.last_err, sizeof s_coproc.last_err, "esp_flasher unreachable");
            s_coproc.last_status = OTA_COPROC_FAILED;
        }
        if (pct_out) *pct_out = s_coproc.last_pct;
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "%s", s_coproc.last_err);
        return s_coproc.last_status;
    }

    char st[24] = "";
    char ph[24] = "";
    char er[64] = "";
    long pct = 0;
    bool busy = false;
    (void)api_json_str(reply, "state", st, sizeof st);
    (void)api_json_str(reply, "phase", ph, sizeof ph);
    (void)api_json_str(reply, "error", er, sizeof er);
    (void)api_json_int(reply, "pct", &pct);
    (void)api_json_bool(reply, "busy", &busy);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    s_coproc.last_pct = (uint8_t)pct;
    snprintf(s_coproc.last_err, sizeof s_coproc.last_err, "%s", er);

    ota_coproc_status_t res = OTA_COPROC_IDLE;
    if (strcmp(st, "flashing") == 0 || strcmp(st, "rolling_back") == 0 || busy) {
        s_coproc.seen_active = true;
        res = OTA_COPROC_RUNNING;
    } else if (strcmp(st, "testing") == 0) {
        s_coproc.seen_active = true;
        res = (strcmp(ph, "verified") == 0) ? OTA_COPROC_VERIFIED : OTA_COPROC_RUNNING;
    } else if (strcmp(st, "rolled_back") == 0) {
        res = OTA_COPROC_ROLLED_BACK;
    } else if (strcmp(st, "failed") == 0) {
        res = OTA_COPROC_FAILED;
    } else {
        /* "idle" and !busy: allow startup grace while esp_flasher enters OP_BOOT_WAIT/scan */
        if (!s_coproc.seen_active && (uint32_t)(now - s_coproc.op_start_ms) < 5000u) {
            res = OTA_COPROC_RUNNING;
        } else {
            res = OTA_COPROC_IDLE;
        }
    }

    s_coproc.last_status = res;
    if (pct_out) *pct_out = s_coproc.last_pct;
    if (err_out && err_cap > 0) snprintf(err_out, err_cap, "%s", s_coproc.last_err);
    return res;
}

static int p_coproc_confirm(void *ctx, ota_coproc_target_t target) {
    (void)ctx;
    if (target != OTA_COPROC_ESP32C6) return -1;
    char reply[160];
    int rc = pex_bus_call("esp_flasher.confirm", "{}", reply, sizeof reply);
    return (rc >= 0) ? 0 : -1;
}

static int p_coproc_rollback_start(void *ctx, ota_coproc_target_t target) {
    (void)ctx;
    if (target != OTA_COPROC_ESP32C6) return -1;
    if (!pex_gw_ensure()) return -1;

    uint32_t now = to_ms_since_boot(get_absolute_time());
    memset(&s_coproc, 0, sizeof s_coproc);
    s_coproc.op_start_ms = now;
    s_coproc.in_rollback = true;
    s_coproc.last_status = OTA_COPROC_RUNNING;

    int lrc = pex_gw_launch_one("esp_flasher", NULL,
                                "{\"auto_check\":false,\"auto_stop\":false,\"boot_delay_ms\":0}");
    if (lrc < 0 || lrc == 2) return -1;

    char reply[160];
    int brc = pex_bus_call("esp_flasher.rollback", "{}", reply, sizeof reply);
    if (brc < 0) {
        /* If esp_flasher's own boot recovery already started/finished rollback, succeed. */
        char st_reply[320];
        if (pex_bus_call("esp_flasher.status", "{}", st_reply, sizeof st_reply) >= 0) {
            char st[24] = "";
            if (api_json_str(st_reply, "state", st, sizeof st) &&
                (strcmp(st, "rolling_back") == 0 || strcmp(st, "rolled_back") == 0)) {
                s_coproc.seen_active = true;
                return 0;
            }
        }
        return -1;
    }
    return 0;
}
#endif

/* ---- Module state --------------------------------------------------------- */

static ota_pkg_t  *s_pkg;
static uint8_t     s_pkg_where;
static ota_tbyb_t *s_tbyb;
static uint8_t     s_tbyb_where;
static ota_pkg_last_info_t s_last;

static void fill_tbyb_io(ota_tbyb_io_t *io) {
    memset(io, 0, sizeof *io);
    io->fs_open_read     = p_fs_open_read;
    io->fs_read          = p_fs_read;
    io->fs_read_at       = p_fs_read_at;
    io->fs_open_write    = p_fs_open_write;
    io->fs_write         = p_fs_write;
    io->fs_close         = p_fs_close;
    io->fs_replace       = p_fs_replace;
    io->fs_remove        = p_fs_remove;
    io->fs_mkdir         = p_fs_mkdir;
    io->fs_stat          = p_fs_stat;
    io->buy_pending      = p_buy_pending;
    io->buy              = p_buy;
    io->slot_active      = p_slot_active;
    io->reboot           = p_reboot;
    io->probe_uplink     = p_probe_uplink;
    io->probe_icmp_ping  = p_probe_icmp;
    io->probe_ble_ready  = p_probe_ble_ready;
    io->probe_c6_ready   = p_probe_c6_ready;
    io->probe_pipe_client = p_probe_pipe_client;
#if CONFIG_PEX
    io->pex_install_step = p_pex_install_step;
    io->pex_uninstall    = p_pex_uninstall;
#endif
    io->launch_coproc_flasher  = p_launch_coproc;
    io->discard_pending_coproc = p_discard_coproc;
#if CONFIG_RADIO_ESP_C6 && CONFIG_PEX
    io->coproc_flash_start     = p_coproc_flash_start;
    io->coproc_poll            = p_coproc_poll;
    io->coproc_confirm         = p_coproc_confirm;
    io->coproc_rollback_start  = p_coproc_rollback_start;
#endif
    io->emit_event       = p_emit_event;
}

static const char *local_board_name(void) {
#if CONFIG_BOARD_FRUIT_JAM
    return "adafruit_fruit_jam";
#elif CONFIG_BOARD_PICO2_W
    return "pico2_w";
#elif CONFIG_BOARD_PICO2
    return "pico2";
#elif CONFIG_BOARD_PICO_W
    return "pico_w";
#elif CONFIG_BOARD_WAVESHARE_RP2350B_PLUS_W
    return "waveshare_rp2350b_plus_w";
#else
    return "";
#endif
}

static const char *local_arch_name(void) {
#if defined(__riscv)
    return "rp2350-riscv";
#elif defined(PICO_RP2040) && PICO_RP2040
    return "rp2040-arm";
#else
    return "rp2350-arm";
#endif
}

static const char *local_pex_arch_name(void) {
#if defined(__riscv)
    return "h3";
#elif defined(PICO_RP2040) && PICO_RP2040
    return "m0";
#else
    return "m33";
#endif
}

/* ---- Public API ----------------------------------------------------------- */

void ota_pkg_pico_boot_recover(void) {
    /* Fast check: if ota/state.json does not exist, zero overhead on normal boot. */
    size_t sz = 0;
    if (!fs_stat("ota/state.json", &sz)) return;
    ota_tbyb_io_t io;
    fill_tbyb_io(&io);
    int rc = ota_tbyb_boot_recover(&io);
    if (rc > 0) {
        printf("ota: recovered from failed TBYB trial; backed-up configs restored\n");
    }
}

void ota_pkg_pico_init(void) {
    size_t sz = 0;
    if (!fs_stat("ota/state.json", &sz)) return;
    if (s_tbyb) return;
    s_tbyb = (ota_tbyb_t *)ota_buf_alloc(sizeof *s_tbyb, &s_tbyb_where);
    if (!s_tbyb) {
        printf("ota: warning: unable to allocate ota_tbyb_t (%u B)\n", (unsigned)sizeof *s_tbyb);
        return;
    }
    ota_tbyb_io_t io;
    fill_tbyb_io(&io);
    uint32_t now = to_ms_since_boot(get_absolute_time());
    if (ota_tbyb_init(s_tbyb, &io, now) != OTA_TBYB_OK || !ota_tbyb_active(s_tbyb)) {
        ota_buf_free(s_tbyb, s_tbyb_where);
        s_tbyb = NULL;
        s_tbyb_where = 0;
    }
}

void ota_pkg_pico_poll(uint32_t now_ms) {
    if (!s_tbyb) return;
    ota_tbyb_poll(s_tbyb, now_ms);
    if (!ota_tbyb_active(s_tbyb)) {
        ping_reset();
#if CONFIG_PEX
        pex_step_cleanup(true);
#endif
        ota_buf_free(s_tbyb, s_tbyb_where);
        s_tbyb = NULL;
        s_tbyb_where = 0;
    }
}

int ota_pkg_pico_stream_begin(const ota_pkg_fw_hooks_t *fw, bool allow_unsigned,
                              bool arm_def, bool reboot_def) {
    if (s_pkg) ota_pkg_pico_stream_abort();
    memset(&s_last, 0, sizeof s_last);
    s_pkg = (ota_pkg_t *)ota_buf_alloc(sizeof *s_pkg, &s_pkg_where);
    if (!s_pkg) {
        s_last.err_code = OTA_PKG_ERR_NOSPC;
        snprintf(s_last.err_msg, sizeof s_last.err_msg, "out of RAM for ota_pkg_t");
        return OTA_PKG_ERR_NOSPC;
    }
    ota_pkg_io_t io;
    memset(&io, 0, sizeof io);
    io.ctx               = fw ? fw->ctx : NULL;
    io.fs_open_read      = p_fs_open_read;
    io.fs_read           = p_fs_read;
    io.fs_open_write     = p_fs_open_write;
    io.fs_write          = p_fs_write;
    io.fs_close          = p_fs_close;
    io.fs_replace        = p_fs_replace;
    io.fs_remove         = p_fs_remove;
    io.fs_mkdir          = p_fs_mkdir;
    io.fs_stat           = p_fs_stat;
    io.fs_free_bytes     = p_fs_free_bytes;
    if (fw) {
        io.fw_begin          = fw->fw_begin;
        io.fw_write          = fw->fw_write;
        io.fw_finish         = fw->fw_finish;
        io.fw_abort          = fw->fw_abort;
        io.running_fw_sha256 = fw->running_fw_sha256;
    }
    io.on_event          = p_emit_event;

    ota_pkg_opts_t opts;
    ota_pkg_opts_init(&opts);
    opts.mode                 = OTA_PKG_MODE_STREAM;
    opts.allow_unsigned       = allow_unsigned;
    opts.dev_unsigned_enabled = (CONFIG_PEX_ALLOW_UNSIGNED != 0);
    opts.arm_default          = arm_def;
    opts.reboot_default       = reboot_def;
    opts.board                = local_board_name();
    opts.arch                 = local_arch_name();
    opts.pex_arch             = local_pex_arch_name();
    int me = ota_slot_active();
    opts.active_slot          = (int8_t)me;
    opts.target_slot          = (int8_t)(me >= 0 ? (me ^ 1) : -1);

    int rc = ota_pkg_init(s_pkg, &io, &opts);
    if (rc != OTA_PKG_OK) {
        s_last.err_code = rc;
        snprintf(s_last.err_msg, sizeof s_last.err_msg, "%s", s_pkg->err_msg);
        ota_buf_free(s_pkg, s_pkg_where);
        s_pkg = NULL;
        s_pkg_where = 0;
    }
    return rc;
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

int ota_pkg_pico_stream_feed(const uint8_t *data, size_t len) {
    if (!s_pkg) return OTA_PKG_ERR_ARG;
    int rc = ota_pkg_feed(s_pkg, data, len);
    if (rc != OTA_PKG_OK) capture_last_err();
    return rc;
}

int ota_pkg_pico_stream_finish(ota_pkg_result_t *out_res) {
    if (!s_pkg) return OTA_PKG_ERR_ARG;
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
    ota_buf_free(s_pkg, s_pkg_where);
    s_pkg = NULL;
    s_pkg_where = 0;

    /* For non-FW packages (configs/assets/PEX only), immediately kick off
     * post-confirm / config-trial execution via ota_tbyb_init(). */
    if (rc == OTA_PKG_OK && !res.has_fw_flash && (res.has_post_confirm || res.needs_tbyb)) {
        ota_pkg_pico_init();
    }
    return rc;
}

void ota_pkg_pico_stream_abort(void) {
    if (!s_pkg) return;
    capture_last_err();
    ota_pkg_abort(s_pkg);
    ota_buf_free(s_pkg, s_pkg_where);
    s_pkg = NULL;
    s_pkg_where = 0;
}

int ota_pkg_pico_apply_path(const char *path, bool arm, bool reboot, bool allow_unsigned,
                            char *err_buf, size_t err_cap) {
    (void)allow_unsigned;
    /* Leverage ota_seq_start_path() which streams sd:/ or lfs:/ cooperatively
     * directly into img_mgmt_stream_* (which auto-detects ustar .ota.tar!). */
    return ota_seq_start_path(path, arm, reboot, err_buf, err_cap);
}

bool ota_pkg_pico_tbyb_active(void) {
    return s_tbyb && ota_tbyb_active(s_tbyb);
}

bool ota_pkg_pico_busy(void) {
    return s_pkg != NULL || ota_pkg_pico_tbyb_active();
}

int ota_pkg_pico_confirm(const char *channel) {
    if (!ota_pkg_pico_tbyb_active()) return OTA_TBYB_ERR_NOT_ACTIVE;
    return ota_tbyb_confirm(s_tbyb, channel ? channel : "pipe");
}

int ota_pkg_pico_abort(const char *reason) {
    if (s_pkg) ota_pkg_pico_stream_abort();
    if (!ota_pkg_pico_tbyb_active()) return 0;
    uint32_t now = to_ms_since_boot(get_absolute_time());
    return ota_tbyb_abort(s_tbyb, reason ? reason : "aborted", now);
}

size_t ota_pkg_pico_status_json(char *dst, size_t cap) {
    if (!dst || cap < 3) return 0;
    if (s_tbyb) {
        return ota_tbyb_status_json(s_tbyb, to_ms_since_boot(get_absolute_time()), dst, cap);
    }
    if (s_pkg) {
        int n = snprintf(dst, cap,
                         "{\"active\":true,\"pkg_id\":\"%s\",\"phase\":\"%s\",\"verified_files\":%lu}",
                         s_pkg->manifest.pkg_id, ota_phase_name(s_pkg->phase),
                         (unsigned long)s_pkg->verified_count);
        return n > 0 ? (size_t)n : 0;
    }
    int n = snprintf(dst, cap, "{\"active\":false,\"phase\":\"idle\"}");
    return n > 0 ? (size_t)n : 0;
}

void ota_pkg_pico_last_info(ota_pkg_last_info_t *out) {
    if (out) *out = s_last;
}
