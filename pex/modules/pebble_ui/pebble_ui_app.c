/*
 * BTGW Dynamic Pebble UI Protocol (PUI v1) PEX Module (pebble_ui)
 *
 * - Registers the dedicated 128-bit BTGW-PUI GATT Service:
 *     Service:      b7600001-5055-4900-8000-00805f9b34fb
 *     PUI_TO_GW:    b7600002-5055-4900-8000-00805f9b34fb (Write / Write-No-Rsp)
 *     PUI_TO_WATCH: b7600003-5055-4900-8000-00805f9b34fb (Indicate / Notify)
 *     PUI_CAPS:     b7600004-5055-4900-8000-00805f9b34fb (Read)
 *   Matching OrlovSA/PebbleOS wristla/ble-central's native ble_central_channel_open()
 *   wire framing (uint16_be length + 1..1024 B payload).
 * - Exposes pui.* bus ops over /ws, BLE NUS, Serial, and sibling pex_bus_call() so
 *   any PEX module or Lua script can mount into the Pebble Root Tree "/", register
 *   screens, relocatable Main-Page widgets, 24x24 icons, and stream live patches.
 * - Registers the standardized PEX UI web app at js/pexui/pebble_ui/index.js.
 */
#include "pex.h"
#include "pui_chan.h"
#include "pui_core.h"

#include <string.h>

#define snprintf pex_snprintf

PEX_META_STR("description", "Generic Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)");

PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_bus_has_subs);
PEX_WEAK_IMPORT(pex_bus_call);
PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_alloc);
PEX_WEAK_IMPORT(pex_psram_free);
PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);
PEX_WEAK_IMPORT(pex_bt_listen);
PEX_WEAK_IMPORT(pex_bt_unlisten);
PEX_WEAK_IMPORT(pex_bt_role);
PEX_WEAK_IMPORT(pex_bt_periph_state);
PEX_WEAK_IMPORT(pex_bt_mtu);
PEX_WEAK_IMPORT(pex_gatt_begin);
PEX_WEAK_IMPORT(pex_gatt_service);
PEX_WEAK_IMPORT(pex_gatt_characteristic);
PEX_WEAK_IMPORT(pex_gatt_commit);
PEX_WEAK_IMPORT(pex_gatt_on_read);
PEX_WEAK_IMPORT(pex_gatt_indicate);
PEX_WEAK_IMPORT(pex_gatt_notify);
PEX_WEAK_IMPORT(pex_gatt_subs);
PEX_WEAK_IMPORT(pex_gatt_advertise_service);
PEX_WEAK_IMPORT(pex_gatt_reset);
PEX_WEAK_IMPORT(pex_fs_open);
PEX_WEAK_IMPORT(pex_fs_read);
PEX_WEAK_IMPORT(pex_fs_write);
PEX_WEAK_IMPORT(pex_fs_close);

static pui_core_t *s_core;
static int         s_core_psram;
static pui_chan_t  s_chan;

static int      s_running;
static int      s_listen_id;
static int      s_ble_reg;
static int      s_chr_rx   = -1;
static int      s_chr_tx   = -1;
static int      s_chr_caps = -1;
static uint8_t  s_peer_addr[6];
static int      s_have_peer;
static int      s_sub_mode;

static const pex_ev_desc_t K_PUI_EVENTS[] = {
    { "pui.patch",   PEX_EV_HIGH,  0u },
    { "pui.tree",    PEX_EV_STATE, 0u },
    { "pui.replace", PEX_EV_STATE, 0u },
    { "pui.modal",   PEX_EV_STATE, 0u },
    { "pui.toast",   PEX_EV_STATE, 0u },
    { "pui.vibe",    PEX_EV_STATE, 0u },
    { "pui.status",  PEX_EV_STATE, 0u },
};

static const char *const K_PUI_OPS[] = {
    "pui.status",
    "pui.open",
    "pui.home",
    "pui.home_set",
    "pui.widgets",
    "pui.icons",
    "pui.act",
    "pui.close",
    "pui.mount",
    "pui.unmount",
    "pui.screen",
    "pui.replace",
    "pui.widget",
    "pui.icon",
    "pui.patch",
    "pui.toast",
    "pui.vibe",
};

static void fmt_mac(const uint8_t a[6], char out[20]) {
    snprintf(out, 20u, "%02X:%02X:%02X:%02X:%02X:%02X",
             a[0], a[1], a[2], a[3], a[4], a[5]);
}

static int alloc_core(void) {
    if (s_core) return PEX_OK;
    s_core_psram = 0;
    if (pex_has(PEX_GROUP_PSRAM) >= 0x00010000u &&
        pex_avail(pex_psram_info) && pex_avail(pex_psram_alloc)) {
        pex_psram_info_t pi;
        if (pex_psram_info(&pi) == PEX_OK && pi.present && pi.largest_free >= sizeof(*s_core)) {
            s_core = (pui_core_t *)pex_psram_alloc(sizeof(*s_core));
            if (s_core) s_core_psram = 1;
        }
    }
    if (!s_core) {
        s_core = (pui_core_t *)pex_alloc_long(sizeof(*s_core));
    }
    if (!s_core) return PEX_ENOMEM;
    return PEX_OK;
}

static void free_core(void) {
    if (!s_core) return;
    if (s_core_psram && pex_avail(pex_psram_free)) pex_psram_free(s_core);
    else pex_free(s_core);
    s_core = NULL;
    s_core_psram = 0;
}

static int on_core_act(const char *mod, const char *path, const char *params,
                       char *reply, size_t cap, void *ctx) {
    (void)path; (void)ctx;
    if (!mod || !mod[0] || !pex_avail(pex_bus_call)) return -1;
    char op[40];
    snprintf(op, sizeof op, "%s.pui_act", mod);
    return pex_bus_call(op, params ? params : "{}", reply, cap);
}

static void sync_ble_status(void) {
    if (!s_core) return;
    s_core->ble_registered = (s_ble_reg != 0);
    s_core->ble_sub_mode = s_sub_mode;
    s_core->ble_mtu = s_chan.mtu;
    s_core->ble_rx_msgs = s_chan.rx_msgs;
    s_core->ble_tx_msgs = s_chan.tx_msgs;
    if (s_have_peer) fmt_mac(s_peer_addr, s_core->ble_peer);
    else s_core->ble_peer[0] = '\0';
}

/* Emit event to subscribed /ws / NUS / Serial pipes AND to active BLE PUI watch */
static void on_core_emit(const char *topic, const char *json, void *ctx) {
    (void)ctx;
    if (!topic || !json) return;
    if (!pex_avail(pex_bus_has_subs) || pex_bus_has_subs(topic)) {
        pex_bus_emit(topic, json);
    }
    if (s_have_peer && s_sub_mode > 0) {
        static char frame[PUI_CHAN_MAX_MSG + 1u];
        int n = snprintf(frame, sizeof frame, "{\"evt\":\"%s\",\"data\":%s}", topic, json);
        if (n > 0 && (size_t)n <= PUI_CHAN_MAX_MSG) {
            (void)pui_chan_send(&s_chan, (const uint8_t *)frame, (size_t)n);
            sync_ble_status();
        }
    }
}

static void on_deck_save(const char *deck_json, void *ctx) {
    (void)ctx;
    if (!deck_json || !pex_avail(pex_fs_open) || !pex_avail(pex_fs_write) || !pex_avail(pex_fs_close)) {
        return;
    }
    int fd = pex_fs_open("cfg/pui_home.json", PEX_FS_WRITE, NULL, NULL);
    if (fd >= 0) {
        (void)pex_fs_write(fd, deck_json, strlen(deck_json), NULL, NULL);
        (void)pex_fs_close(fd);
    }
}

static void load_saved_deck(void) {
    if (!pex_avail(pex_fs_open) || !pex_avail(pex_fs_read) || !pex_avail(pex_fs_close)) return;
    int fd = pex_fs_open("cfg/pui_home.json", PEX_FS_READ, NULL, NULL);
    if (fd < 0) return;
    char buf[256];
    int n = pex_fs_read(fd, buf, sizeof(buf) - 1u, NULL, NULL);
    (void)pex_fs_close(fd);
    if (n > 0) {
        buf[n] = '\0';
        (void)pui_core_load_deck_json(s_core, buf);
    }
}

/* Complete JSON-RPC message arrived from Pebble over PUI_TO_GW */
static void on_chan_rx(const uint8_t *msg, size_t len, void *ctx) {
    (void)ctx;
    if (!s_core || !msg || len == 0u) return;
    static char out[PUI_CHAN_MAX_MSG + 1u];
    int n = pui_core_handle_rpc_frame(s_core, (const char *)msg, out, sizeof out);
    sync_ble_status();
    if (n > 0 && (size_t)n <= PUI_CHAN_MAX_MSG) {
        (void)pui_chan_send(&s_chan, (const uint8_t *)out, (size_t)n);
    }
}

/* Send one ATT_MTU-3 chunk over PUI_TO_WATCH (Indicate for ble_central_channel, or Notify) */
static int on_chan_tx_chunk(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    if (!s_have_peer || s_chr_tx < 0 || !chunk || len == 0u) return PEX_ESTATE;
    if (s_sub_mode == 2 && pex_avail(pex_gatt_indicate)) {
        return pex_gatt_indicate(s_peer_addr, s_chr_tx, chunk, (uint16_t)len);
    }
    if (s_sub_mode == 1 && pex_avail(pex_gatt_notify)) {
        int rc = pex_gatt_notify(s_peer_addr, s_chr_tx, chunk, (uint16_t)len);
        if (rc >= 0) {
            /* Notify has no ATT confirmation event, so advance immediately */
            pui_chan_on_tx_done(&s_chan, 0);
        }
        return rc;
    }
    return PEX_ESTATE;
}

static int on_caps_read(void *arg, const pex_gatt_read_t *req) {
    (void)arg;
    if (!req || !req->out || req->max_len == 0u) return PEX_EINVAL;
    char buf[96];
    int n = snprintf(buf, sizeof buf, "{\"pui\":1,\"max\":%u,\"rev\":%lu}",
                     (unsigned)PUI_CHAN_MAX_MSG, (unsigned long)(s_core ? s_core->tree_rev : 0u));
    if (n < 0) return PEX_EIO;
    if (req->offset >= (uint16_t)n) return 0;
    size_t avail = (size_t)n - req->offset;
    if (avail > req->max_len) avail = req->max_len;
    memcpy(req->out, buf + req->offset, avail);
    return (int)avail;
}

static int try_register_ble(void) {
    if (!pex_avail(pex_gatt_begin) || !pex_avail(pex_gatt_service) ||
        !pex_avail(pex_gatt_characteristic) || !pex_avail(pex_gatt_commit)) {
        return PEX_ENOTSUP;
    }
    int rc = pex_gatt_begin();
    if (rc != PEX_OK) return rc;

    rc = pex_gatt_service(PUI_SVC_UUID);
    if (rc != PEX_OK) { if (pex_avail(pex_gatt_reset)) pex_gatt_reset(); return rc; }

    /* Open unauthenticated access per wristla/ble-central (connects unencrypted). */
    s_chr_rx   = pex_gatt_characteristic(PUI_TO_GW_UUID, 0x04 | 0x08);    /* WRITE_NO_RSP | WRITE */
    s_chr_tx   = pex_gatt_characteristic(PUI_TO_WATCH_UUID, 0x10 | 0x20); /* NOTIFY | INDICATE */
    s_chr_caps = pex_gatt_characteristic(PUI_CAPS_UUID, 0x02);            /* READ */
    if (s_chr_rx < 0 || s_chr_tx < 0 || s_chr_caps < 0) {
        if (pex_avail(pex_gatt_reset)) pex_gatt_reset();
        s_chr_rx = s_chr_tx = s_chr_caps = -1;
        return PEX_ENOMEM;
    }

    rc = pex_gatt_commit();
    if (rc != PEX_OK) {
        if (pex_avail(pex_gatt_reset)) pex_gatt_reset();
        s_chr_rx = s_chr_tx = s_chr_caps = -1;
        return rc;
    }

    if (pex_avail(pex_gatt_on_read)) pex_gatt_on_read(s_chr_caps, on_caps_read, NULL);
    if (pex_avail(pex_gatt_advertise_service)) pex_gatt_advertise_service(PUI_SVC_UUID, 1);
    s_ble_reg = 1;
    sync_ble_status();
    pex_log(PEX_LOG_INFO, "pebble_ui: PUI GATT service registered (rx=%d tx=%d caps=%d)",
            s_chr_rx, s_chr_tx, s_chr_caps);
    return PEX_OK;
}

static void on_bt_event(void *arg, const pex_bt_event_t *e) {
    (void)arg;
    if (!s_running || !e) return;
    switch (e->kind) {
    case PEX_BT_PERIPH_STATE: {
        int enabled = (e->status & PEX_BT_PERIPH_ENABLED) != 0;
        if (enabled && !s_ble_reg) {
            (void)try_register_ble();
        } else if (!enabled && s_ble_reg) {
            if (pex_avail(pex_gatt_reset)) pex_gatt_reset();
            s_ble_reg = 0;
            s_chr_rx = s_chr_tx = s_chr_caps = -1;
            s_have_peer = 0;
            s_sub_mode = 0;
            pui_chan_reset(&s_chan);
            sync_ble_status();
        }
        break;
    }
    case PEX_BT_LINK_UP:
        if (e->status == 1) {
            memcpy(s_peer_addr, e->addr, 6u);
            s_have_peer = 1;
            pui_chan_reset(&s_chan);
            if (pex_avail(pex_bt_mtu)) {
                int m = pex_bt_mtu(e->addr);
                if (m >= 23) pui_chan_set_mtu(&s_chan, (uint16_t)m);
            }
            sync_ble_status();
            on_core_emit("pui.status", "{\"ble_connected\":true}", NULL);
        }
        break;
    case PEX_BT_LINK_DOWN:
        if (s_have_peer && memcmp(s_peer_addr, e->addr, 6u) == 0) {
            s_have_peer = 0;
            s_sub_mode = 0;
            pui_chan_reset(&s_chan);
            sync_ble_status();
            on_core_emit("pui.status", "{\"ble_connected\":false}", NULL);
        }
        break;
    case PEX_BT_LOCAL_SUB:
        if (e->chr == s_chr_tx) {
            memcpy(s_peer_addr, e->addr, 6u);
            s_have_peer = (e->status > 0);
            s_sub_mode = (int)e->status;
            if (pex_avail(pex_bt_mtu)) {
                int m = pex_bt_mtu(e->addr);
                if (m >= 23) pui_chan_set_mtu(&s_chan, (uint16_t)m);
            }
            sync_ble_status();
        }
        break;
    case PEX_BT_LOCAL_WRITE:
        if (e->chr == s_chr_rx && e->data && e->len > 0u) {
            if (!s_have_peer) {
                memcpy(s_peer_addr, e->addr, 6u);
                s_have_peer = 1;
            }
            (void)pui_chan_feed_rx(&s_chan, e->data, e->len);
            sync_ble_status();
        }
        break;
    case PEX_BT_LOCAL_IND_DONE:
        if (e->chr == s_chr_tx) {
            pui_chan_on_tx_done(&s_chan, (int)e->status);
            sync_ble_status();
        }
        break;
    default:
        break;
    }
}

static int op_pui_dispatch(void *arg, const char *params, char *reply, size_t cap) {
    const char *op = (const char *)arg;
    if (!s_core) return PEX_ESTATE;
    sync_ble_status();
    int n = pui_core_dispatch(s_core, op, params, reply, cap);
    if (n < 0) return (n == -11) ? PEX_ENOENT : PEX_EINVAL;
    return n;
}

static int on_tick(void *arg) {
    (void)arg;
    if (!s_running || !s_core) return PEX_OK;
    pui_chan_kick(&s_chan);
    bool want_emit = (s_have_peer && s_sub_mode > 0) ||
                     (!pex_avail(pex_bus_has_subs) || pex_bus_has_subs("pui.patch"));
    uint32_t up = pex_ms();
    uint32_t heap_pct = 38u + ((up / 1000u) % 24u);
    pui_core_tick(s_core, up, heap_pct, "OK", want_emit);
    pex_sched_after(1000u, on_tick, NULL);
    return PEX_OK;
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host; (void)arg;
    switch (reason) {
    case PEX_INIT: {
        int rc = alloc_core();
        if (rc < 0) return rc;
        pui_core_init(s_core, on_core_emit, on_deck_save, NULL);
        pui_core_set_act_handler(s_core, on_core_act, NULL);
        pui_chan_init(&s_chan, on_chan_rx, on_chan_tx_chunk, NULL);
        return PEX_OK;
    }

    case PEX_APP_RUN:
        if (!s_core) {
            int rc = alloc_core();
            if (rc < 0) return rc;
            pui_core_init(s_core, on_core_emit, on_deck_save, NULL);
            pui_core_set_act_handler(s_core, on_core_act, NULL);
        }
        s_running = 1;
        load_saved_deck();
        if (pex_avail(pex_bus_declare_events)) {
            (void)pex_bus_declare_events(K_PUI_EVENTS,
                (uint32_t)(sizeof(K_PUI_EVENTS) / sizeof(K_PUI_EVENTS[0])));
        }
        for (size_t i = 0; i < sizeof(K_PUI_OPS) / sizeof(K_PUI_OPS[0]); i++) {
            (void)pex_bus_op(K_PUI_OPS[i], op_pui_dispatch, (void *)K_PUI_OPS[i]);
        }
        if (pex_avail(pex_ui_register)) {
            (void)pex_ui_register("pebble_ui", "Pebble UI", "js/pexui/pebble_ui/index.js");
        }
        if (pex_avail(pex_bt_listen)) {
            s_listen_id = pex_bt_listen(NULL, on_bt_event, NULL);
        }
        if (pex_avail(pex_bt_periph_state) && (pex_bt_periph_state() & PEX_BT_PERIPH_ENABLED)) {
            (void)try_register_ble();
        }
        pex_sched_after(1000u, on_tick, NULL);
        pex_log(PEX_LOG_INFO, "pebble_ui: started (PUI v1, mem=%s, deck=%u)",
                s_core_psram ? "psram" : "heap", (unsigned)s_core->deck_len);
        return PEX_OK;

    case PEX_APP_STOP:
    case PEX_DEINIT:
        s_running = 0;
        for (size_t i = 0; i < sizeof(K_PUI_OPS) / sizeof(K_PUI_OPS[0]); i++) {
            (void)pex_bus_op_remove(K_PUI_OPS[i]);
        }
        if (pex_avail(pex_ui_unregister)) (void)pex_ui_unregister("pebble_ui");
        if (s_listen_id > 0 && pex_avail(pex_bt_unlisten)) {
            (void)pex_bt_unlisten(s_listen_id);
            s_listen_id = 0;
        }
        if (s_ble_reg && pex_avail(pex_gatt_reset)) {
            (void)pex_gatt_reset();
            s_ble_reg = 0;
        }
        s_have_peer = 0;
        s_sub_mode = 0;
        pui_chan_reset(&s_chan);
        if (reason == PEX_DEINIT) free_core();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}
