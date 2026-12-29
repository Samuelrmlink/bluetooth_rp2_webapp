/*
 * PEX bt group on ESP32-C5. NimBLE runs only when CONFIG_C5_BLE=y.
 * With the symbol off every call still links and the int calls return
 * PEX_ENOTSUP, so either image satisfies the import table.
 *
 * Stack callbacks copy into a queue. pex_host_poll delivers it with
 * pex_call. They do not call a PEX module.
 *
 * Addresses at this boundary are display order (addr[0] is the leftmost
 * octet). NimBLE ble_addr_t.val is little-endian and is reversed here.
 *
 * Policy "never" must not complete Just Works. NimBLE does not ask the
 * app before Just Works, so while the policy is never the peripheral
 * security level is 1 (a Pairing Request is rejected before it runs)
 * and a wrapped store read makes the bond count look full. store_status
 * then returns an error from BLE_STORE_EVENT_FULL, which aborts
 * pair_initiate and pair_req_rx before the procedure starts.
 */
#include "ble_pex.h"
#include "bt/le/central.h"
#include "net/pipe_health.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sdkconfig.h"
#include "esp_mac.h"

int pex_bt_addr(const char *s, uint8_t *addr) {
    unsigned v[6];
    if (!s || !addr || sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
                              &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return PEX_EINVAL;
    }
    for (int i = 0; i < 6; i++) addr[i] = (uint8_t)v[i];
    return PEX_OK;
}

void pex_bt_addr_str(const uint8_t *a, char *out) {
    if (!out) return;
    if (!a) {
        snprintf(out, 18, "00:00:00:00:00:00");
        return;
    }
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             a[0], a[1], a[2], a[3], a[4], a[5]);
}

#if !CONFIG_C5_BLE

static int off(void) { return PEX_ENOTSUP; }

/* The scan scheduler (src/pex/pex_scan_sched.c) owns pex_bt_scan*. Its
 * radio layer has no BLE here. */
bool le_scan_start(const le_scan_filter_t *f, uint32_t duration_ms) { (void)f; (void)duration_ms; return false; }
void le_scan_stop(void) {}
bool le_scanning(void) { return false; }
uint32_t le_scan_gen(void) { return 0; }
bool le_bringup_busy(void) { return false; }
int pex_bt_devices(pex_bt_dev_t *out, uint32_t max, const char *name_prefix, const char *uuid128) {
    (void)out; (void)max; (void)name_prefix; (void)uuid128; return off();
}
int pex_bt_uuids128(const uint8_t *addr, char (*out)[37], int max) {
    (void)addr; (void)out; (void)max; return off();
}
int pex_bt_connect(const uint8_t *addr) { (void)addr; return off(); }
int pex_bt_disconnect(const uint8_t *addr) { (void)addr; return off(); }
int pex_bt_state(const uint8_t *addr, int *ready) {
    (void)addr; if (ready) *ready = 0; return off();
}
int pex_bt_mtu(const uint8_t *addr) { (void)addr; return off(); }
int pex_bt_find(const uint8_t *addr, const char *svc_uuid, const char *chr_uuid, int instance) {
    (void)addr; (void)svc_uuid; (void)chr_uuid; (void)instance; return off();
}
int pex_bt_props(const uint8_t *addr, int chr) { (void)addr; (void)chr; return off(); }
int pex_bt_read(const uint8_t *addr, int chr) { (void)addr; (void)chr; return off(); }
int pex_bt_write(const uint8_t *addr, int chr, const void *data, size_t len, int with_response, int want_done) {
    (void)addr; (void)chr; (void)data; (void)len; (void)with_response; (void)want_done; return off();
}
int pex_bt_subscribe(const uint8_t *addr, int chr, int mode) {
    (void)addr; (void)chr; (void)mode; return off();
}
int pex_bt_listen(const uint8_t *addr, pex_bt_fn fn, void *arg) {
    (void)addr; (void)fn; (void)arg; return off();
}
int pex_bt_unlisten(int id) { (void)id; return off(); }
int pex_gatt_begin(void) { return off(); }
int pex_gatt_service(const char *uuid) { (void)uuid; return off(); }
int pex_gatt_characteristic(const char *uuid, int properties) {
    (void)uuid; (void)properties; return off();
}
int pex_gatt_set(const uint8_t *data, uint16_t len) {
    (void)data; (void)len; return off();
}
int pex_gatt_commit(void) { return off(); }
int pex_gatt_name(const char *name) { (void)name; return off(); }
int pex_gatt_update(int chr, const void *data, uint16_t len) {
    (void)chr; (void)data; (void)len; return off();
}
int pex_gatt_on_read(int chr, pex_gatt_read_fn fn, void *arg) {
    (void)chr; (void)fn; (void)arg; return off();
}
int pex_gatt_notify(const uint8_t *addr, int chr, const void *data, uint16_t len) {
    (void)addr; (void)chr; (void)data; (void)len; return off();
}
int pex_gatt_indicate(const uint8_t *addr, int chr, const void *data, uint16_t len) {
    (void)addr; (void)chr; (void)data; (void)len; return off();
}
int pex_gatt_subs(const uint8_t *addr, int chr) { (void)addr; (void)chr; return off(); }
int pex_gatt_advertise_service(const char *uuid, int enable) {
    (void)uuid; (void)enable; return off();
}
int pex_gatt_reset(void) { return off(); }
int pex_adv_data(const uint8_t *adv, uint16_t adv_len, const uint8_t *scan_rsp, uint16_t scan_len) {
    (void)adv; (void)adv_len; (void)scan_rsp; (void)scan_len; return off();
}
int pex_adv_config(uint32_t flags) { (void)flags; return off(); }
int pex_adv_start(uint16_t interval_min, uint16_t interval_max) {
    (void)interval_min; (void)interval_max; return off();
}
int pex_adv_stop(void) { return off(); }
int pex_adv_set_interval(uint16_t min_ms, uint16_t max_ms) {
    (void)min_ms; (void)max_ms; return off();
}
int pex_adv_beacon(const uint8_t *data, uint16_t len, uint32_t duration_ms, uint16_t interval_ms) {
    (void)data; (void)len; (void)duration_ms; (void)interval_ms; return off();
}
int pex_bt_role(const uint8_t *addr) { (void)addr; return off(); }
int pex_bt_periph_state(void) { return 0; }
int pex_gatt_last_error(char *buf, size_t cap) {
    if (buf && cap) snprintf(buf, cap, "BLE peripheral not enabled in this build");
    return PEX_GATT_REJ_UNSUPPORTED;
}
int pex_bt_set_io(const char *io_capability, int mitm) {
    (void)io_capability; (void)mitm; return off();
}
int pex_bt_set_policy(const char *policy) { (void)policy; return off(); }
int pex_bt_passkey(const uint8_t *addr, uint32_t passkey) {
    (void)addr; (void)passkey; return off();
}
int pex_bt_confirm(const uint8_t *addr, int accept) { (void)addr; (void)accept; return off(); }
int pex_bt_forget(const uint8_t *addr) { (void)addr; return off(); }
int pex_bt_pair(const uint8_t *addr) { (void)addr; return off(); }
int pex_bt_set_addr(const uint8_t addr[6], int random) { (void)addr; (void)random; return off(); }

void ble_pex_start(void) {}
void ble_pex_poll(void) {}
int ble_scan_count(void) { return 0; }
int ble_scan_json(int i, char *dst, size_t cap) { (void)i; (void)dst; (void)cap; return -1; }
int ble_scan_next_dirty(char *dst, size_t cap) { (void)dst; (void)cap; return 0; }
void ble_scan_set_ui_active(bool active) { (void)active; }
void ble_pex_unload(pex_mod_t *m) { (void)m; }
int ble_link_view(const uint8_t *addr, ble_link_view_t *v) { (void)addr; (void)v; return PEX_ENOTSUP; }
int ble_link_max(void) { return 0; }
int ble_state(char *addr18) { addr18[0] = 0; return 0; }
int ble_link_at(int i, uint8_t addr[6]) { (void)i; (void)addr; return PEX_ENOTSUP; }
int ble_web_connect(const uint8_t *addr) { (void)addr; return PEX_ENOTSUP; }
int ble_web_disconnect(const uint8_t *addr) { (void)addr; return PEX_ENOTSUP; }
int ble_gatt_summary_json(const uint8_t *addr, char *dst, size_t cap) { (void)addr; (void)dst; (void)cap; return PEX_ENOTSUP; }
int ble_gatt_service_json(const uint8_t *addr, int si, char *dst, size_t cap) { (void)addr; (void)si; (void)dst; (void)cap; return PEX_ENOTSUP; }
int ble_gatt_resolve(const uint8_t *addr, const char *path) { (void)addr; (void)path; return PEX_ENOTSUP; }
int ble_gatt_where(const uint8_t *addr, int chr, int *si, int *k, char *uuid, size_t ucap) {
    (void)addr; (void)chr; (void)si; (void)k; (void)uuid; (void)ucap; return PEX_ENOTSUP;
}
const char *ble_pex_disc_mode_name(ble_disc_mode_t mode) { (void)mode; return "never"; }
bool ble_pex_disc_mode_parse(const char *str, ble_disc_mode_t *out) { (void)str; (void)out; return false; }
void ble_pex_set_disc_mode(ble_disc_mode_t mode) { (void)mode; }
ble_disc_mode_t ble_pex_get_disc_mode(void) { return BLE_DISC_NEVER; }
void ble_pex_set_boot_timeout_s(uint32_t seconds) { (void)seconds; }
uint32_t ble_pex_get_boot_timeout_s(void) { return BLE_BOOT_TIMEOUT_DEF_S; }
uint32_t ble_pex_boot_remaining_s(void) { return 0; }
void ble_pex_set_default_adv_interval_ms(uint16_t ms) { (void)ms; }
uint16_t ble_pex_get_default_adv_interval_ms(void) { return BLE_ADV_INT_DEF_MS; }
void ble_pex_set_discoverable(bool on) { (void)on; }
bool ble_pex_is_discoverable(void) { return false; }
bool ble_pex_is_adv_active(void) { return false; }
bool ble_pex_set_smp(bool enable) { (void)enable; return false; }
bool ble_pex_smp_enabled(void) { return false; }
bool ble_pex_set_ws(bool enable) { (void)enable; return false; }
bool ble_pex_ws_enabled(void) { return false; }
uint16_t ble_pex_mtu_ceiling(void) { return 23; }
uint16_t ble_pex_mtu_get(void) { return 23; }
uint16_t ble_pex_mtu_saved(void) { return 23; }
int ble_pex_mtu_set(uint16_t mtu) { (void)mtu; return PEX_ENOTSUP; }
void ble_pex_mtu_restore(uint16_t pref, uint16_t saved) { (void)pref; (void)saved; }
int ble_pex_request_mtu(const uint8_t addr[6], uint16_t want_mtu, uint16_t *old_mtu_out) {
    (void)addr; (void)want_mtu; (void)old_mtu_out; return PEX_ENOTSUP;
}
int ble_pex_cfg_save(void) { return PEX_ENOTSUP; }
const char *ble_pex_policy_name(void) { return "on_demand"; }
const char *ble_pex_io_name(void) { return "keyboard_display"; }
bool ble_pex_mitm(void) { return false; }
int ble_pex_decline(const uint8_t addr[6]) { (void)addr; return PEX_ENOTSUP; }
int ble_pex_bonds_json(char *dst, size_t cap) {
    if (dst && cap) snprintf(dst, cap, "[]");
    return dst && cap ? 2 : 0;
}
void ble_pex_set_mtu_cb(ble_mtu_cb_t fn) { (void)fn; }
void ble_pex_set_sec_cb(ble_sec_cb_t fn) { (void)fn; }
int ble_pex_last_conn_rc(void) { return 0; }
int ble_pex_last_adv_rc(void) { return 0; }
size_t ble_pex_smp_take(uint8_t *dst, size_t cap, uint16_t *conn_out, uint16_t *handle_out) {
    (void)dst; (void)cap; (void)conn_out; (void)handle_out; return 0;
}
void ble_pex_smp_send_rsp(uint16_t conn, uint16_t handle, const uint8_t *rsp, size_t len) {
    (void)conn; (void)handle; (void)rsp; (void)len;
}
size_t ble_pex_ws_take(char *dst, size_t cap, uint16_t *conn_out) {
    (void)dst; (void)cap; (void)conn_out; return 0;
}
void ble_pex_ws_send_line(uint16_t conn, const char *line, size_t len) {
    (void)conn; (void)line; (void)len;
}
void ble_pex_ws_broadcast_line(const char *line, size_t len) {
    (void)line; (void)len;
}
bool ble_pex_ws_has_subs(void) { return false; }
int ble_pex_ws_list_subs(uint16_t *conns, int max) { (void)conns; (void)max; return 0; }

#else

#include <stdint.h>

#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "fs_lfs.h"
#include "launch_esp.h"
#include "net/wg.h"
#include "mdns_adv.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_att.h"
#include "host/ble_store.h"
#include "host/ble_sm.h"
#include "host/ble_hs_adv.h"
#include "host/ble_hs_mbuf.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "os/os_mbuf.h"
#if CONFIG_BTGW_BLE_GATT_SMP
#include "ota/smp.h"
#endif
#include "port/pex_port.h"

void ble_store_config_init(void);

static const char *TAG = "ble";

#define LISTENERS 8
/* One queued stack event per slot. A slot holds a whole notification at the
 * MTU NimBLE asks for: with ATT_PREFERRED_MTU 256 that is 253 bytes, and a
 * 252-byte slot cut the last byte (the Anker frame checksum) off a full
 * C1000 report. The depth covers a fragmented report arriving between two
 * 50 ms polls. */
#define QDEPTH    CONFIG_BTGW_BLE_EVENT_QUEUE
#if (CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU - 3) > 252
#define QDATA     (CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU - 3)
#else
#define QDATA     252
#endif
#define NSCAN     CONFIG_BTGW_BLE_SCAN_SLOTS
#define NLINK     3
#define DB_SVC    CONFIG_BTGW_BLE_GATT_SERVICES
#define DB_CHR    CONFIG_BTGW_BLE_GATT_CHARS
#define NU16      4
#define NU128     4
#define SVC_MAX   CONFIG_BTGW_BLE_GATTS_SERVICES
#define CHR_MAX   CONFIG_BTGW_BLE_GATTS_CHARS
/* Dedicated service & characteristic slots for System NUS (+ optional MCUmgr SMP). */
#if CONFIG_BTGW_BLE_GATT_SMP
#define GATTS_SVCS   (SVC_MAX + 2)
#define GATTS_CHRS   (SVC_MAX * CHR_MAX + 3)
#else
#define GATTS_SVCS   (SVC_MAX + 1)
#define GATTS_CHRS   (SVC_MAX * CHR_MAX + 2)
#endif
#define GATT_VAL  244
#define ADV_SVC_MAX  6
#define ADV_ROTATE_MS 1500u
#define ADV_LO    0x0020
#define ADV_HI    0x4000
#define ADV_DEF_MIN 0x00A0
#define ADV_DEF_MAX 0x00F0
#define GATTS_OWNER_HOST ((void *)(uintptr_t)1)
#define GATTS_OWNER_SMP  ((void *)(uintptr_t)2)
#define GATTS_OWNER_WS   ((void *)(uintptr_t)3)
#define BT_CFG_PATH "cfg/bt.json"
#define BLE_MTU_MIN 23
#if defined(CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU)
#define BLE_MTU_CEILING CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU
#else
#define BLE_MTU_CEILING 256
#endif

enum { POL_NEVER = 0, POL_ON_DEMAND = 1, POL_ALWAYS = 2 };
enum { DISC_IDLE = 0, DISC_SEC, DISC_MTU, DISC_SVC, DISC_CHR, DISC_DSC };
enum { OP_NONE = 0, OP_READ, OP_WRITE, OP_SUB };
enum { MTU_IDLE = 0, MTU_WAIT_DISC = 1, MTU_WAIT_DELAY = 2, MTU_RECONNECTING = 3, MTU_DIRECT = 4 };

typedef struct {
    int id;
    pex_mod_t *mod;
    pex_bt_fn fn;
    void *arg;
    uint8_t addr[6];
    int any;
} listener_t;

typedef struct {
    pex_bt_event_t ev;
    uint8_t data[QDATA];
} qent_t;

typedef struct {
    int used;
    uint8_t addr[6];
    uint8_t addr_type;
    int8_t rssi;
    char name[31];
    uint8_t connectable;
    uint8_t n_uuid16;
    uint16_t uuid16[NU16];
    uint8_t n_uuid128;
    uint8_t uuid128[NU128][16];
    uint8_t mfg_len;
    uint8_t mfg[31];
    uint32_t last_ms;
    /* Raw payloads for the web scanner (scan.device, scan.list), as the
     * RP2350 registry keeps them. dirty: changed since the last event. */
    uint8_t adv_len, rsp_len, dirty;
    uint8_t adv[31], rsp[31];
} scan_t;

typedef struct {
    ble_uuid_any_t uuid;
    uint16_t start_h, end_h;
    uint8_t first, nchr;
} db_svc_t;

typedef struct {
    ble_uuid_any_t uuid;
    uint8_t props;
    uint16_t def_h, val_h, cccd;
} db_chr_t;

typedef struct {
    int used;
    int connecting;
    int ready;
    int refuse;
    int drop;
    int asked;
    int disc;
    int disc_i;
    int wait_sec;
    uint8_t addr[6];
    uint8_t addr_type;
    uint16_t handle;
    uint16_t mtu;
    int nsvc, nchr;
    db_svc_t svc[DB_SVC];
    db_chr_t chr[DB_CHR];
    struct {
        int kind;
        int chr;
        int want_done;
        int with_rsp;
        int retried;
        int reported;
        uint8_t mode;
        uint16_t len;
        uint8_t data[QDATA];
    } op;
    uint8_t io_action;
    uint8_t io_disp_pin_valid;
    uint32_t io_numcmp;
    /* Set by pex_bt_pair when a bond is already stored. ENC_CHANGE then
     * reports a restore, or asks the poll to delete the bond and pair. */
    int had_bond;
    int rekey;
    /* Who drives the link. web: opened by dev.connect (ble_web.c); owner: the
     * module that called pex_bt_connect. Each side gets PEX_EBUSY on the
     * other's link, so a GATT window and a driver never interleave ops. */
    int web;
    pex_mod_t *owner;
    uint8_t role;        /* PEX_BT_ROLE_CENTRAL (1) or PEX_BT_ROLE_PERIPHERAL (2) */
    uint8_t sc_connect_sent;    /* one-shot Service Changed queued for this peripheral conn */
    uint8_t sc_connect_pending; /* poll sends targeted Service Changed indication to this peer */
    int trunc;           /* discovery found more than DB_SVC/DB_CHR */
} link_t;

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static listener_t s_l[LISTENERS];
static int s_next = 1;
/* Static so a host listener (the role console) does not depend on the PEX
 * pool, and unload cannot free a buffer the poll still reads. */
static qent_t s_qbuf[QDEPTH];
static qent_t *s_q = s_qbuf;
static uint32_t s_qhead, s_qtail, s_dropped, s_trunc;
static uint32_t s_dropped_seen, s_trunc_seen, s_loss_ms;

static scan_t s_scan[NSCAN];
static int s_nscan;
static link_t s_link[NLINK];
static volatile int s_synced;
static volatile int s_policy = POL_ON_DEMAND;
static volatile int s_store_pass;
static uint8_t s_io = BLE_HS_IO_KEYBOARD_DISPLAY;
static int s_mitm;
static uint16_t s_pref_mtu = BLE_MTU_CEILING;
static uint16_t s_saved_mtu = BLE_MTU_CEILING;
static uint8_t s_own;
static int s_rnd_valid;
static uint8_t s_rnd_le[6];

static ble_disc_mode_t s_disc_mode = BLE_DISC_RECENT_BOOT;
static uint32_t s_boot_timeout_s = BLE_BOOT_TIMEOUT_DEF_S;
static uint32_t s_boot_deadline_ms;
static bool s_boot_armed;
static uint16_t s_def_adv_int_ms = BLE_ADV_INT_DEF_MS;
static int s_periph_links;
static char s_custom_name[32];
static char s_adv_last_name[32];

static struct {
    bool active;
    uint8_t data[31];
    uint8_t len;
    uint16_t interval_units;
    uint32_t end_ms;
} s_beacon;

static struct {
    void *owner;
    uint8_t adv[31], rsp[31];
    uint8_t adv_len, rsp_len;
    uint16_t imin, imax;
    uint32_t flags;
    bool want;
    bool hold;
} s_l2;

typedef struct {
    bool used;
    void *owner;
    bool is_128;
    uint16_t u16;
    uint8_t u128[16]; /* little-endian wire order */
} adv_svc_t;
static adv_svc_t s_adv_svcs[ADV_SVC_MAX];
static int s_rot_idx;
static uint32_t s_rot_ms;

static struct {
    void *owner;
    bool active;
    uint16_t min_units;
    uint16_t max_units;
} s_int_ov;

static uint8_t s_adv_layer_live; /* 0=off, 1=beacon, 2=custom, 3=layer3 */
static uint8_t s_adv_live_conn_mode;
static uint8_t s_adv_live_disc_mode;
static uint8_t s_adv_live_own;
static uint16_t s_adv_live_imin;
static uint16_t s_adv_live_imax;
static uint8_t s_adv_last_adv[31];
static uint8_t s_adv_last_scan[31];
static uint8_t s_adv_last_adv_len;
static uint8_t s_adv_last_scan_len;
static bool s_adv_dirty;
static int s_last_periph_flags = -1;
static ble_disc_mode_t s_last_periph_mode = BLE_DISC_NEVER;
static int s_last_rej;
static char s_last_rej_msg[96];

static void set_rej(int rej, const char *msg) {
    s_last_rej = rej;
    snprintf(s_last_rej_msg, sizeof s_last_rej_msg, "%s", msg ? msg : "");
}

/* Live per-link ATT MTU request state (gatt.mtu). */
static struct {
    bool active;
    uint8_t stage;
    uint8_t addr[6];
    uint8_t addr_type;
    int was_web;
    uint16_t old_mtu;
    uint16_t want_mtu;
    uint32_t deadline_ms;
    uint32_t next_ms;
} s_mtu_req;
static ble_mtu_result_t s_mtu_done;
static int s_mtu_done_pending;
static ble_mtu_cb_t s_mtu_cb;

#define SECQ_DEPTH 8
typedef struct {
    uint8_t addr[6];
    int kind;
    uint32_t value;
    char detail[16];
} sec_ev_t;
static sec_ev_t s_secq[SECQ_DEPTH];
static uint32_t s_secq_head, s_secq_tail;
static ble_sec_cb_t s_sec_cb;

static const struct { const char *name; uint8_t cap; } IO_NAMES[] = {
    { "no_input_no_output", BLE_HS_IO_NO_INPUT_OUTPUT },
    { "display_only",       BLE_HS_IO_DISPLAY_ONLY },
    { "display_yes_no",     BLE_HS_IO_DISPLAY_YESNO },
    { "keyboard_only",      BLE_HS_IO_KEYBOARD_ONLY },
    { "keyboard_display",   BLE_HS_IO_KEYBOARD_DISPLAY },
};

static ble_store_read_fn *s_orig_read;
static ble_store_status_fn *s_orig_status;

#define STAGE_BLOB_MAX 1536
typedef struct {
    ble_uuid_any_t uuid;
    uint32_t flags;
    uint8_t smp;
    int id;
    uint16_t vlen;
    uint16_t voff;
} stage_chr_t;
static struct {
    bool active;
    void *owner;
    int nsvc;
    struct {
        ble_uuid_any_t uuid;
        int nchr;
        stage_chr_t chr[CHR_MAX];
    } svc[SVC_MAX];
    uint8_t blob[STAGE_BLOB_MAX];
    uint16_t blob_used;
} s_stage;
static uint8_t s_gatt_bytes[GATT_VAL];
static uint16_t s_gatt_len;
static int s_gatt_have;

typedef struct {
    bool used;
    void *owner;
    ble_uuid_any_t uuid;
    struct ble_gatt_svc_def svc_def[2]; /* persistent for NimBLE ha_cb_arg */
    struct ble_gatt_chr_def chr_defs[CHR_MAX + 1];
    uint8_t nchr;
    int chr_slots[CHR_MAX];
    uint16_t start_handle;
    uint16_t end_handle;
} gatts_svc_t;

typedef struct {
    bool used;
    void *owner;
    int id;
    ble_uuid_any_t uuid;
    uint32_t flags;
    uint8_t smp;
    uint8_t ws_role; /* 1 = NUS RX, 2 = NUS TX */
    uint16_t val_handle;
    uint16_t vlen;
    uint8_t val[GATT_VAL];
    pex_gatt_read_fn read_fn;
    void *read_arg;
    uint8_t subs[NLINK];
    uint8_t ind_busy[NLINK];
} gatts_chr_t;

static gatts_svc_t s_gsvcs[GATTS_SVCS];
static gatts_chr_t s_gchrs[GATTS_CHRS];
static int s_next_chr_id;
#if CONFIG_BTGW_BLE_GATT_SMP
static bool s_smp_enabled;
static bool s_smp_svc_live;
#endif
static bool s_ws_enabled = true;
static bool s_ws_svc_live;
static int  s_ws_tx_slot = -1;
static pipe_health_t s_ws_health[NLINK];

static ble_scan_rate_t s_scan_rate = {
    .idle_interval_ms = 100u,
    .idle_window_ms   = 30u,
    .conn_interval_ms = 150u,
    .conn_window_ms   = 30u,
    .connect_retries  = 2u,
};

static uint16_t ms_to_ble_units(uint16_t ms) {
    uint32_t u = ((uint32_t)ms * 8u + 2u) / 5u; /* ms / 0.625 */
    if (u < 0x0010u) u = 0x0010u;
    if (u > 0x4000u) u = 0x4000u;
    return (uint16_t)u;
}

void ble_pex_scan_rate_get(ble_scan_rate_t *out) {
    if (out) *out = s_scan_rate;
}

bool ble_pex_scan_rate_set(const ble_scan_rate_t *in) {
    if (!in) return false;
    if (in->idle_interval_ms < 30u || in->idle_interval_ms > 2000u ||
        in->idle_window_ms < 10u || in->idle_window_ms > in->idle_interval_ms ||
        in->conn_interval_ms < 30u || in->conn_interval_ms > 2000u ||
        in->conn_window_ms < 10u || in->conn_window_ms > in->conn_interval_ms ||
        in->connect_retries > 5u) {
        return false;
    }
    s_scan_rate = *in;
    return true;
}

static SemaphoreHandle_t s_read_sem;
static struct {
    int pending;
    int done;
    int aborted;
    int rc;
    int chr_id;
    uint16_t offset;
    uint16_t max_len;
    uint16_t out_len;
    uint8_t addr[6];
    pex_mod_t *mod;
    pex_gatt_read_fn fn;
    void *arg;
    uint8_t buf[GATT_VAL];
} s_read_req;

#if CONFIG_BTGW_BLE_GATT_SMP
static struct {
    int ready;
    uint16_t conn;
    uint16_t handle;
    uint16_t rx_len;
    uint16_t rx_want;
    uint32_t rx_ms;
    uint8_t rx[SMP_BUF];
} s_smp;
#endif

#define BLE_WS_RX_BUF 3072
static struct {
    uint16_t conn;
    uint16_t rx_len;
    uint16_t ready_lines; /* number of '\n'-terminated lines buffered in rx[0..rx_len) */
    uint32_t rx_ms;
    char rx[BLE_WS_RX_BUF];
} s_ws;

#if CONFIG_BTGW_BLE_GATT_SMP
static const char SMP_SVC[] = "8d53dc1d-1db7-4cd3-868b-8a527460aa84";
static const char SMP_CHR[] = "da2e7828-fbce-4e01-ae9e-261174997c48";
/* 8d53dc1d-1db7-4cd3-868b-8a527460aa84 in little-endian ADV wire order. */
static const uint8_t SMP_UUID128_LE[16] = {
    0x84, 0xaa, 0x60, 0x74, 0x52, 0x8a, 0x8b, 0x86,
    0xd3, 0x4c, 0xb7, 0x1d, 0x1d, 0xdc, 0x53, 0x8d
};
#endif
/* Standard Nordic UART Service (NUS) carrying newline-delimited /ws JSON. */
static const char NUS_SVC[] = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
static const char NUS_RX[]  = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
static const char NUS_TX[]  = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
/* 6e400001-b5a3-f393-e0a9-e50e24dcca9e in little-endian ADV wire order. */
static const uint8_t NUS_UUID128_LE[16] = {
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e
};

static void addr_from_le(uint8_t disp[6], const uint8_t le[6]) {
    for (int i = 0; i < 6; i++) disp[i] = le[5 - i];
}
static void addr_to_le(uint8_t le[6], const uint8_t disp[6]) {
    for (int i = 0; i < 6; i++) le[i] = disp[5 - i];
}
static int addr_is(const uint8_t *a, const uint8_t *b) {
    return a && b && memcmp(a, b, 6) == 0;
}
static int popcount8(uint8_t v) {
    int n = 0;
    while (v) { n += v & 1; v >>= 1; }
    return n;
}

static void uuid_pex(const ble_uuid_t *u, char *dst, size_t cap) {
    dst[0] = 0;
    if (!u || cap == 0) return;
    if (u->type == BLE_UUID_TYPE_16) {
        snprintf(dst, cap, "%04x", BLE_UUID16(u)->value);
        return;
    }
    if (u->type == BLE_UUID_TYPE_32) {
        snprintf(dst, cap, "%08lx", (unsigned long)BLE_UUID32(u)->value);
        return;
    }
    if (u->type != BLE_UUID_TYPE_128) return;
    const uint8_t *v = BLE_UUID128(u)->value;
    static const uint8_t base[12] = {
        0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00
    };
    if (memcmp(v, base, 12) == 0 && v[14] == 0 && v[15] == 0) {
        snprintf(dst, cap, "%04x", (unsigned)(v[12] | (v[13] << 8)));
        return;
    }
    snprintf(dst, cap,
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             v[15], v[14], v[13], v[12], v[11], v[10], v[9], v[8],
             v[7], v[6], v[5], v[4], v[3], v[2], v[1], v[0]);
}

static int parse_uuid(const char *s, ble_uuid_any_t *out) {
    if (!s || !out) return -1;
    return ble_uuid_from_str(out, s) == 0 ? 0 : -1;
}

static bool uuid_is_reserved_chr(const ble_uuid_t *u) {
    if (!u || u->type != BLE_UUID_TYPE_16) return false;
    uint16_t v = BLE_UUID16(u)->value;
    return v == 0x2A00 || v == 0x2A01 || v == 0x2A05 ||
           v == 0x2B29 || v == 0x2B2A || v == 0x2B3A;
}

static bool uuid_matches_str(const ble_uuid_t *u, const char *s) {
    ble_uuid_any_t other;
    return u && parse_uuid(s, &other) == 0 && ble_uuid_cmp(u, &other.u) == 0;
}

static int att_of(uint16_t st) {
    if (st >= BLE_HS_ERR_ATT_BASE && st < BLE_HS_ERR_ATT_BASE + 0x100)
        return (int)(st - BLE_HS_ERR_ATT_BASE);
    return 0;
}
static int wants_sec(int att) {
    return att == 0x05 || att == 0x08 || att == 0x0c || att == 0x0f;
}
static int nim_rc(int rc) {
    if (rc == 0) return PEX_OK;
    if (rc == BLE_HS_EBUSY || rc == BLE_HS_EALREADY) return PEX_EBUSY;
    if (rc == BLE_HS_EINVAL) return PEX_EINVAL;
    if (rc == BLE_HS_ENOTCONN || rc == BLE_HS_EDISABLED) return PEX_ESTATE;
    if (rc == BLE_HS_ENOENT) return PEX_ENOENT;
    return PEX_EIO;
}

static link_t *link_by_addr(const uint8_t *addr) {
    if (!addr) return NULL;
    for (int i = 0; i < NLINK; i++) {
        if (s_link[i].used && addr_is(s_link[i].addr, addr)) return &s_link[i];
    }
    return NULL;
}
static int link_up_for(const uint8_t *addr) {
    link_t *l = link_by_addr(addr);
    return l && !l->connecting;
}
static link_t *link_by_handle(uint16_t h) {
    for (int i = 0; i < NLINK; i++) {
        if (s_link[i].used && !s_link[i].connecting && s_link[i].handle == h) return &s_link[i];
    }
    return NULL;
}
static link_t *link_connecting(void) {
    for (int i = 0; i < NLINK; i++) {
        if (s_link[i].used && s_link[i].connecting) return &s_link[i];
    }
    return NULL;
}
static int link_index(const link_t *l) { return (int)(l - s_link); }
static int any_busy(void) {
    for (int i = 0; i < NLINK; i++) {
        if (!s_link[i].used) continue;
        if (s_link[i].connecting || s_link[i].disc != DISC_IDLE) return 1;
    }
    return 0;
}
static int free_link_exists(void) {
    for (int i = 0; i < NLINK; i++) {
        if (!s_link[i].used) return 1;
    }
    return 0;
}

static void sec_push(const uint8_t *addr, int kind, uint32_t value, const char *detail) {
    taskENTER_CRITICAL(&s_mux);
    if (s_secq_head - s_secq_tail >= SECQ_DEPTH) s_secq_tail++;
    sec_ev_t *e = &s_secq[s_secq_head++ % SECQ_DEPTH];
    memset(e, 0, sizeof *e);
    if (addr) memcpy(e->addr, addr, 6);
    e->kind = kind;
    e->value = value;
    if (detail) {
        size_t n = strlen(detail);
        if (n >= sizeof e->detail) n = sizeof e->detail - 1;
        memcpy(e->detail, detail, n);
        e->detail[n] = 0;
    }
    taskEXIT_CRITICAL(&s_mux);
}

static void mtu_req_finish(const char *status, uint16_t got, bool changed, const char *msg) {
    ble_mtu_result_t res;
    memset(&res, 0, sizeof res);
    taskENTER_CRITICAL(&s_mux);
    if (!s_mtu_req.active) { taskEXIT_CRITICAL(&s_mux); return; }
    memcpy(res.addr, s_mtu_req.addr, 6);
    res.previous = s_mtu_req.old_mtu;
    res.requested = s_mtu_req.want_mtu;
    res.mtu = got;
    res.changed = changed;
    s_mtu_req.active = false;
    s_mtu_req.stage = MTU_IDLE;
    taskEXIT_CRITICAL(&s_mux);
    snprintf(res.status, sizeof res.status, "%s", status ? status : "failed");
    snprintf(res.message, sizeof res.message, "%s", msg ? msg : "");
    ble_att_set_preferred_mtu(s_pref_mtu);
    taskENTER_CRITICAL(&s_mux);
    s_mtu_done = res;
    s_mtu_done_pending = 1;
    taskEXIT_CRITICAL(&s_mux);
}

static void mtu_req_finish_got(uint16_t got) {
    uint16_t old = 0, want = 0;
    taskENTER_CRITICAL(&s_mux);
    if (!s_mtu_req.active) { taskEXIT_CRITICAL(&s_mux); return; }
    old = s_mtu_req.old_mtu;
    want = s_mtu_req.want_mtu;
    taskEXIT_CRITICAL(&s_mux);
    bool changed = (got != old);
    char msg[96];
    const char *st;
    if (got == want && changed) {
        st = "ok";
        snprintf(msg, sizeof msg, "MTU changed: %u -> %u", (unsigned)old, (unsigned)got);
    } else if (got == want) {
        st = "unchanged";
        snprintf(msg, sizeof msg, "MTU confirmed at %u", (unsigned)got);
    } else if (changed) {
        st = "capped";
        snprintf(msg, sizeof msg, "MTU changed: %u -> %u (device capped below %u)",
                 (unsigned)old, (unsigned)got, (unsigned)want);
    } else {
        st = "unchanged";
        snprintf(msg, sizeof msg, "MTU stayed at %u (device did not accept %u)",
                 (unsigned)got, (unsigned)want);
    }
    mtu_req_finish(st, got, changed, msg);
}

static void emit(const uint8_t *addr, int kind, int chr, const void *data, uint16_t len, int status) {
    taskENTER_CRITICAL(&s_mux);
    if (!s_q) { taskEXIT_CRITICAL(&s_mux); return; }
    int n = 0;
    for (int i = 0; i < LISTENERS; i++) n += s_l[i].fn != NULL;
    if (!n) { taskEXIT_CRITICAL(&s_mux); return; }
    if (s_qhead - s_qtail >= QDEPTH) { s_qtail++; s_dropped++; }
    qent_t *e = &s_q[s_qhead++ % QDEPTH];
    memset(e, 0, sizeof *e);
    if (addr) memcpy(e->ev.addr, addr, 6);
    e->ev.kind = (uint8_t)kind;
    e->ev.chr = (int16_t)chr;
    e->ev.status = (int16_t)status;
    e->ev.len = len > QDATA ? QDATA : len;
    if (data && e->ev.len) memcpy(e->data, data, e->ev.len);
    taskEXIT_CRITICAL(&s_mux);
}

static void link_clear(link_t *l) { memset(l, 0, sizeof *l); }

static void fail_link(link_t *l) {
    uint8_t addr[6];
    memcpy(addr, l->addr, 6);
    l->disc = DISC_IDLE;
    l->ready = 0;
    l->op.kind = OP_NONE;
    emit(addr, PEX_BT_FAILED, -1, NULL, 0, 0);
    int mtu_fail = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_mtu_req.active && s_mtu_req.stage == MTU_RECONNECTING && addr_is(addr, s_mtu_req.addr)) {
        mtu_fail = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (mtu_fail) mtu_req_finish("failed", 0, false, "GATT discovery failed after reconnect");
}

static int issue_op(link_t *l);
static int gap_event(struct ble_gap_event *ev, void *arg);

static void start_svc(link_t *l);
static void start_chr(link_t *l);
static void start_dsc(link_t *l);

static int on_mtu(uint16_t conn, const struct ble_gatt_error *err, uint16_t mtu, void *arg) {
    (void)conn; (void)err;
    link_t *l = &s_link[(int)(intptr_t)arg];
    if (!l->used || l->disc != DISC_MTU) return 0;
    if (mtu >= 23) l->mtu = mtu;
    start_svc(l);
    return 0;
}
static int on_svc(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg) {
    (void)conn;
    link_t *l = &s_link[(int)(intptr_t)arg];
    if (!l->used || l->disc != DISC_SVC) return 0;
    if (err->status == 0 && svc) {
        if (l->nsvc >= DB_SVC) l->trunc = 1;
        if (l->nsvc < DB_SVC) {
            db_svc_t *s = &l->svc[l->nsvc++];
            memset(s, 0, sizeof *s);
            ble_uuid_copy(&s->uuid, &svc->uuid.u);
            s->start_h = svc->start_handle;
            s->end_h = svc->end_handle;
        }
        return 0;
    }
    if (err->status == BLE_HS_EDONE) {
        l->disc_i = 0;
        start_chr(l);
        return 0;
    }
    fail_link(l);
    return 0;
}
static int on_chr(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg) {
    (void)conn;
    link_t *l = &s_link[(int)(intptr_t)arg];
    if (!l->used || l->disc != DISC_CHR) return 0;
    if (err->status == 0 && chr) {
        if (l->nchr >= DB_CHR) l->trunc = 1;
        if (l->disc_i < l->nsvc && l->nchr < DB_CHR) {
            db_chr_t *c = &l->chr[l->nchr];
            memset(c, 0, sizeof *c);
            ble_uuid_copy(&c->uuid, &chr->uuid.u);
            c->props = chr->properties;
            c->def_h = chr->def_handle;
            c->val_h = chr->val_handle;
            if (l->svc[l->disc_i].nchr == 0) l->svc[l->disc_i].first = (uint8_t)l->nchr;
            l->svc[l->disc_i].nchr++;
            l->nchr++;
        }
        return 0;
    }
    if (err->status == BLE_HS_EDONE) {
        l->disc_i++;
        start_chr(l);
        return 0;
    }
    fail_link(l);
    return 0;
}
static int on_dsc(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val, const struct ble_gatt_dsc *dsc, void *arg) {
    (void)conn; (void)chr_val;
    link_t *l = &s_link[(int)(intptr_t)arg];
    if (!l->used || l->disc != DISC_DSC) return 0;
    if (err->status == 0 && dsc) {
        if (l->disc_i < l->nchr && ble_uuid_u16(&dsc->uuid.u) == 0x2902)
            l->chr[l->disc_i].cccd = dsc->handle;
        return 0;
    }
    l->disc_i++;
    start_dsc(l);
    return 0;
}

static void become_ready(link_t *l) {
    uint8_t addr[6];
    memcpy(addr, l->addr, 6);
    l->disc = DISC_IDLE;
    l->ready = 1;
    emit(addr, PEX_BT_READY, -1, NULL, 0, 0);
    int mtu_done = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_mtu_req.active && s_mtu_req.stage == MTU_RECONNECTING && addr_is(addr, s_mtu_req.addr)) {
        mtu_done = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (mtu_done) {
        uint16_t got = l->mtu ? l->mtu : ble_att_mtu(l->handle);
        if (got < BLE_MTU_MIN) got = BLE_MTU_MIN;
        mtu_req_finish_got(got);
    }
}
static void start_dsc(link_t *l) {
    while (l->disc_i < l->nchr) {
        db_chr_t *c = &l->chr[l->disc_i];
        if (!(c->props & (BLE_GATT_CHR_PROP_NOTIFY | BLE_GATT_CHR_PROP_INDICATE))) {
            l->disc_i++;
            continue;
        }
        uint16_t end = 0;
        for (int s = 0; s < l->nsvc; s++) {
            db_svc_t *sv = &l->svc[s];
            if (l->disc_i >= sv->first && l->disc_i < sv->first + sv->nchr) {
                end = sv->end_h;
                if (l->disc_i + 1 < sv->first + sv->nchr) {
                    uint16_t nxt = l->chr[l->disc_i + 1].def_h;
                    if (nxt > 0) end = (uint16_t)(nxt - 1);
                }
                break;
            }
        }
        if (c->val_h == 0 || c->val_h >= end) { l->disc_i++; continue; }
        l->disc = DISC_DSC;
        /* NimBLE takes the characteristic VALUE handle and searches from
         * the next one. Passing val_h + 1 skipped the first descriptor (the
         * CCCD), and with one descriptor the range was empty (rc 3), so
         * notifications could not be enabled. */
        int rc = ble_gattc_disc_all_dscs(l->handle, c->val_h, end, on_dsc, (void *)(intptr_t)link_index(l));
        if (rc) { l->disc_i++; continue; }
        return;
    }
    become_ready(l);
}
static void start_chr(link_t *l) {
    if (l->disc_i >= l->nsvc) {
        l->disc_i = 0;
        start_dsc(l);
        return;
    }
    db_svc_t *s = &l->svc[l->disc_i];
    l->disc = DISC_CHR;
    int rc = ble_gattc_disc_all_chrs(l->handle, s->start_h, s->end_h, on_chr, (void *)(intptr_t)link_index(l));
    if (rc) fail_link(l);
}
static void start_svc(link_t *l) {
    l->nsvc = 0;
    l->nchr = 0;
    l->trunc = 0;
    l->disc = DISC_SVC;
    l->ready = 0;
    int rc = ble_gattc_disc_all_svcs(l->handle, on_svc, (void *)(intptr_t)link_index(l));
    if (rc) fail_link(l);
}
static void start_discover(link_t *l) {
    l->disc = DISC_MTU;
    l->mtu = ble_att_mtu(l->handle);
    int rc = ble_gattc_exchange_mtu(l->handle, on_mtu, (void *)(intptr_t)link_index(l));
    if (rc) start_svc(l);
}

static int on_gatt(uint16_t conn, const struct ble_gatt_error *err,
                   struct ble_gatt_attr *attr, void *arg);

static void clear_op(link_t *l) { memset(&l->op, 0, sizeof l->op); }

static void complete_op(link_t *l, int status, const void *data, uint16_t len) {
    uint8_t addr[6];
    int kind = l->op.kind;
    int chr = l->op.chr;
    int want = l->op.want_done;
    memcpy(addr, l->addr, 6);
    clear_op(l);
    if (kind == OP_READ) emit(addr, PEX_BT_READ, chr, data, len, status);
    else if (kind == OP_WRITE && want) emit(addr, PEX_BT_WRITE, chr, NULL, 0, status);
}

static int issue_op(link_t *l) {
    void *arg = (void *)(intptr_t)link_index(l);
    int rc = BLE_HS_EINVAL;
    if (l->op.chr < 0 || l->op.chr >= l->nchr) return BLE_HS_ENOENT;
    db_chr_t *c = &l->chr[l->op.chr];
    if (l->op.kind == OP_READ) {
        rc = ble_gattc_read(l->handle, c->val_h, on_gatt, arg);
    } else if (l->op.kind == OP_WRITE) {
        if (l->op.with_rsp)
            rc = ble_gattc_write_flat(l->handle, c->val_h, l->op.data, l->op.len, on_gatt, arg);
        else
            rc = ble_gattc_write_no_rsp_flat(l->handle, c->val_h, l->op.data, l->op.len);
    } else if (l->op.kind == OP_SUB) {
        if (!c->cccd) return BLE_HS_ENOENT;
        uint8_t v[2] = { l->op.mode == 1 ? 0x01 : l->op.mode == 2 ? 0x02 : 0x00, 0 };
        rc = ble_gattc_write_flat(l->handle, c->cccd, v, 2, on_gatt, arg);
    }
    return rc;
}

static int on_gatt(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg) {
    (void)conn;
    link_t *l = &s_link[(int)(intptr_t)arg];
    if (!l->used || l->op.kind == OP_NONE) return 0;
    if (err->status == BLE_HS_EDONE) {
        if (!l->op.reported) complete_op(l, 0, NULL, 0);
        else clear_op(l);
        return 0;
    }
    if (err->status == 0) {
        uint8_t buf[QDATA];
        uint16_t n = 0;
        if (l->op.kind == OP_READ && attr && attr->om)
            ble_hs_mbuf_to_flat(attr->om, buf, sizeof buf, &n);
        l->op.reported = 1;
        complete_op(l, 0, buf, n);
        return 0;
    }
    int att = att_of((uint16_t)err->status);
    if (wants_sec(att)) {
        sec_push(l->addr, BLE_SEC_CB_REQUIRED, (uint32_t)att, ble_pex_policy_name());
        if (s_policy == POL_ON_DEMAND && !l->op.retried) {
            l->op.retried = 1;
            l->wait_sec = 1;
            if (ble_gap_security_initiate(l->handle) == 0) return 0;
            l->wait_sec = 0;
        }
    }
    int st = att ? att : (err->status & 0xff) << 8;
    complete_op(l, st, NULL, 0);
    return 0;
}

/* Port of RP2350 scan_emit_ok() dedup/hysteresis: emit on first sighting in a
 * UI scan session, identity/fingerprint change (name/connectable/uuids/mfg),
 * or >=10 dB RSSI step at most once per 2 s. Never emit during background PEX
 * driver hunts when no explicit gateway/UI scan (scan.start) is active. */
#define SCAN_EMIT_SLOTS 32
typedef struct {
    bool used;
    uint8_t addr[6];
    uint32_t gen;
    uint32_t ms;
    uint32_t fp;
    int8_t rssi;
} scan_emit_t;
static scan_emit_t s_scan_emit[SCAN_EMIT_SLOTS];
static uint32_t s_emit_gen = 1;
static bool s_ui_scan_active = false;

static uint32_t scan_fp(const scan_t *d) {
    uint32_t h = 2166136261u;
    for (const char *p = d->name; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    h ^= d->connectable ? 1u : 0u;
    h ^= (uint32_t)d->n_uuid16 << 8;
    for (uint8_t i = 0; i < d->n_uuid16 && i < NU16; i++) h = (h ^ d->uuid16[i]) * 16777619u;
    h ^= d->mfg_len;
    for (uint8_t i = 0; i < d->mfg_len && i < 4; i++) h = (h ^ d->mfg[i]) * 16777619u;
    return h;
}

/* Caller holds s_mux. */
static bool scan_emit_ok(const scan_t *d) {
    uint32_t gen = s_emit_gen;
    uint32_t fp = scan_fp(d);
    scan_emit_t *slot = NULL;
    scan_emit_t *free_s = NULL;
    scan_emit_t *old = NULL;
    for (int i = 0; i < SCAN_EMIT_SLOTS; i++) {
        scan_emit_t *e = &s_scan_emit[i];
        if (e->used && memcmp(e->addr, d->addr, 6) == 0) { slot = e; break; }
        if (!e->used && !free_s) free_s = e;
        if (e->used && (!old || (int32_t)(e->ms - old->ms) < 0)) old = e;
    }
    if (!slot) slot = free_s ? free_s : old;
    if (!slot) return true;
    bool fresh = !slot->used || slot->gen != gen || memcmp(slot->addr, d->addr, 6) != 0;
    int dr = (int)d->rssi - (int)slot->rssi;
    if (dr < 0) dr = -dr;
    bool rssi = !fresh && slot->fp == fp && dr >= 10 && (uint32_t)(d->last_ms - slot->ms) >= 2000u;
    bool ident = !fresh && slot->fp != fp;
    if (!fresh && !rssi && !ident) return false;
    slot->used = true;
    memcpy(slot->addr, d->addr, 6);
    slot->gen = gen;
    slot->ms = d->last_ms;
    slot->fp = fp;
    slot->rssi = d->rssi;
    return true;
}

void ble_scan_set_ui_active(bool active) {
    taskENTER_CRITICAL(&s_mux);
    if (active) {
        s_emit_gen++;
        if (!s_emit_gen) s_emit_gen = 1;
    }
    for (int i = 0; i < s_nscan; i++) s_scan[i].dirty = 0;
    s_ui_scan_active = active;
    taskEXIT_CRITICAL(&s_mux);
}

static void note_adv(const struct ble_gap_disc_desc *d) {
    uint8_t disp[6];
    addr_from_le(disp, d->addr.val);
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof f);
    if (d->length_data && d->data) ble_hs_adv_parse_fields(&f, d->data, d->length_data);
    taskENTER_CRITICAL(&s_mux);
    scan_t *s = NULL;
    for (int i = 0; i < s_nscan; i++) {
        if (addr_is(s_scan[i].addr, disp)) { s = &s_scan[i]; break; }
    }
    int rsp = d->event_type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP;
    if (!s) {
        if (rsp) { taskEXIT_CRITICAL(&s_mux); return; }
        if (s_nscan < NSCAN) {
            s = &s_scan[s_nscan++];
        } else {
            /* Full: the entry heard from longest ago gives way, so a new
             * device (the charger a driver is hunting) is never shut out. */
            s = &s_scan[0];
            for (int i = 1; i < s_nscan; i++) {
                if ((int32_t)(s_scan[i].last_ms - s->last_ms) < 0) s = &s_scan[i];
            }
        }
        memset(s, 0, sizeof *s);
        memcpy(s->addr, disp, 6);
        s->used = 1;
        s->addr_type = d->addr.type;
    }
    s->rssi = d->rssi;
    s->last_ms = pex_port_ms();
    if (!rsp) {
        s->connectable = d->event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
                         d->event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND;
        s->addr_type = d->addr.type;
    }
    if (f.name && f.name_len) {
        size_t n = f.name_len > 30 ? 30 : f.name_len;
        memcpy(s->name, f.name, n);
        s->name[n] = 0;
    }
    if (f.num_uuids16) {
        s->n_uuid16 = f.num_uuids16 > NU16 ? NU16 : f.num_uuids16;
        for (int i = 0; i < s->n_uuid16; i++) s->uuid16[i] = f.uuids16[i].value;
    }
    if (f.num_uuids128) {
        s->n_uuid128 = f.num_uuids128 > NU128 ? NU128 : f.num_uuids128;
        for (int i = 0; i < s->n_uuid128; i++) {
            const uint8_t *v = f.uuids128[i].value;
            for (int b = 0; b < 16; b++) s->uuid128[i][b] = v[15 - b];
        }
    }
    if (f.mfg_data && f.mfg_data_len) {
        s->mfg_len = f.mfg_data_len > 31 ? 31 : f.mfg_data_len;
        memcpy(s->mfg, f.mfg_data, s->mfg_len);
    }
    uint8_t dl = d->length_data > 31 ? 31 : d->length_data;
    if (rsp) { memcpy(s->rsp, d->data, dl); s->rsp_len = dl; }
    else { memcpy(s->adv, d->data, dl); s->adv_len = dl; }
    if (s_ui_scan_active && scan_emit_ok(s)) s->dirty = 1;
    taskEXIT_CRITICAL(&s_mux);
}

/* ---- scan table as JSON (the RP2350's bt_device_json shape) ---------------- */

static size_t hex_put(char *dst, size_t cap, const uint8_t *b, size_t n) {
    static const char H[] = "0123456789abcdef";
    size_t w = 0;
    for (size_t i = 0; i < n && w + 2 < cap; i++) {
        dst[w++] = H[b[i] >> 4];
        dst[w++] = H[b[i] & 15];
    }
    if (w < cap) dst[w] = 0;
    return w;
}

/* A device name is whatever the peripheral broadcast: escape it. */
static size_t name_put(char *dst, size_t cap, const char *name) {
    size_t w = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p && w + 7 < cap; p++) {
        if (*p == '"' || *p == '\\') { dst[w++] = '\\'; dst[w++] = (char)*p; }
        else if (*p < 0x20 || *p >= 0x7f) w += (size_t)snprintf(dst + w, cap - w, "\\u%04x", *p);
        else dst[w++] = (char)*p;
    }
    if (w < cap) dst[w] = 0;
    return w;
}

/* Caller holds s_mux or owns a copy. */
static size_t scan_json(const scan_t *d, char *dst, size_t cap) {
    size_t n = (size_t)snprintf(dst, cap,
        "{\"addr\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"transport\":\"le\","
        "\"addr_type\":%u,\"rssi\":%d,\"connectable\":%s,\"connected\":%s",
        d->addr[0], d->addr[1], d->addr[2], d->addr[3], d->addr[4], d->addr[5],
        d->addr_type, d->rssi, d->connectable ? "true" : "false",
        link_up_for(d->addr) ? "true" : "false");
    if (d->name[0] && n + 80 < cap) {
        n += (size_t)snprintf(dst + n, cap - n, ",\"name\":\"");
        n += name_put(dst + n, cap - n, d->name);
        n += (size_t)snprintf(dst + n, cap - n, "\"");
    }
    if (d->mfg_len && n + 2u * d->mfg_len + 16 < cap) {
        n += (size_t)snprintf(dst + n, cap - n, ",\"mfg_data\":\"");
        n += hex_put(dst + n, cap - n, d->mfg, d->mfg_len);
        n += (size_t)snprintf(dst + n, cap - n, "\"");
    }
    if (d->n_uuid16 && n + 24 + 7u * d->n_uuid16 < cap) {
        n += (size_t)snprintf(dst + n, cap - n, ",\"service_uuids\":[");
        for (int i = 0; i < d->n_uuid16; i++)
            n += (size_t)snprintf(dst + n, cap - n, "%s\"%04x\"", i ? "," : "", d->uuid16[i]);
        n += (size_t)snprintf(dst + n, cap - n, "]");
    }
    if (d->n_uuid128 && n + 16 + 40u * d->n_uuid128 < cap) {
        n += (size_t)snprintf(dst + n, cap - n, ",\"uuids128\":[");
        for (int i = 0; i < d->n_uuid128; i++) {
            const uint8_t *b = d->uuid128[i];
            n += (size_t)snprintf(dst + n, cap - n,
                "%s\"%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X\"", i ? "," : "",
                b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
        }
        n += (size_t)snprintf(dst + n, cap - n, "]");
    }
    if (d->adv_len && n + 2u * d->adv_len + 12 < cap) {
        n += (size_t)snprintf(dst + n, cap - n, ",\"adv\":\"");
        n += hex_put(dst + n, cap - n, d->adv, d->adv_len);
        n += (size_t)snprintf(dst + n, cap - n, "\"");
    }
    if (d->rsp_len && n + 2u * d->rsp_len + 12 < cap) {
        n += (size_t)snprintf(dst + n, cap - n, ",\"rsp\":\"");
        n += hex_put(dst + n, cap - n, d->rsp, d->rsp_len);
        n += (size_t)snprintf(dst + n, cap - n, "\"");
    }
    if (n + 2 < cap) n += (size_t)snprintf(dst + n, cap - n, "}");
    return n;
}

int ble_scan_count(void) { return s_nscan; }

int ble_scan_json(int i, char *dst, size_t cap) {
    scan_t copy;
    taskENTER_CRITICAL(&s_mux);
    int ok = i >= 0 && i < s_nscan;
    if (ok) copy = s_scan[i];
    taskEXIT_CRITICAL(&s_mux);
    return ok ? (int)scan_json(&copy, dst, cap) : -1;
}

int ble_scan_next_dirty(char *dst, size_t cap) {
    scan_t copy;
    int found = 0;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_nscan; i++) {
        if (s_scan[i].dirty) { s_scan[i].dirty = 0; copy = s_scan[i]; found = 1; break; }
    }
    taskEXIT_CRITICAL(&s_mux);
    return found ? (int)scan_json(&copy, dst, cap) : 0;
}

static void adv_on_periph_connect(void);
static void adv_on_periph_disconnect(void);
static void gatts_on_disconnect(const uint8_t addr[6], int link_idx);
static int  gatts_find_chr_by_handle(uint16_t handle);
#if CONFIG_BTGW_BLE_GATT_SMP
static int  gatts_apply_smp(bool enable);
#endif
static int  gatts_apply_ws(bool enable);
static int  adv_eval(bool force);

static void after_connect(link_t *l) {
    uint8_t addr[6];
    memcpy(addr, l->addr, 6);
    l->mtu = 23;
    emit(addr, PEX_BT_LINK_UP, -1, NULL, 0, 0);
    if (s_policy == POL_NEVER) {
        start_discover(l);
        return;
    }
    if (s_policy == POL_ALWAYS) {
        int rc = ble_gap_security_initiate(l->handle);
        if (rc == 0 || rc == BLE_HS_EALREADY) {
            if (rc == 0) { l->disc = DISC_SEC; return; }
        }
    }
    start_discover(l);
}

static int gap_event(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        note_adv(&ev->disc);
        return 0;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        return 0;
    case BLE_GAP_EVENT_CONNECT: {
        link_t *l = link_connecting();
        if (ev->connect.status != 0) {
            if (l) {
                uint8_t addr[6];
                memcpy(addr, l->addr, 6);
                link_clear(l);
                emit(addr, PEX_BT_FAILED, -1, NULL, 0, ev->connect.status & 0xff);
                int mtu_fail = 0;
                taskENTER_CRITICAL(&s_mux);
                if (s_mtu_req.active && s_mtu_req.stage == MTU_RECONNECTING && addr_is(addr, s_mtu_req.addr)) {
                    mtu_fail = 1;
                }
                taskEXIT_CRITICAL(&s_mux);
                if (mtu_fail) mtu_req_finish("failed", 0, false, "Could not reconnect to negotiate MTU");
            }
            return 0;
        }
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(ev->connect.conn_handle, &desc) != 0) {
            ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            if (l) link_clear(l);
            return 0;
        }
        if (desc.role == BLE_GAP_ROLE_SLAVE) {
            link_t *pl = NULL;
            for (int i = 0; i < NLINK; i++) if (!s_link[i].used) { pl = &s_link[i]; break; }
            if (!pl) {
                ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                return 0;
            }
            memset(pl, 0, sizeof *pl);
            pl->used = 1;
            pl->connecting = 0;
            pl->role = PEX_BT_ROLE_PERIPHERAL;
            pl->handle = ev->connect.conn_handle;
            pl->mtu = ble_att_mtu(pl->handle);
            addr_from_le(pl->addr, desc.peer_id_addr.val);
            pl->addr_type = desc.peer_id_addr.type;
            adv_on_periph_connect();
            {
                struct ble_gap_upd_params uparams = {
                    .itvl_min = 12,
                    .itvl_max = 24,
                    .latency = 0,
                    .supervision_timeout = 400,
                    .min_ce_len = 0,
                    .max_ce_len = 0,
                };
                ble_gap_update_params(ev->connect.conn_handle, &uparams);
            }
            emit(pl->addr, PEX_BT_LINK_UP, -1, NULL, 0, 1);
            return 0;
        }
        if (!l) {
            for (int i = 0; i < NLINK; i++) if (!s_link[i].used) { l = &s_link[i]; break; }
            if (!l) {
                ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                return 0;
            }
            memset(l, 0, sizeof *l);
            l->used = 1;
            addr_from_le(l->addr, desc.peer_id_addr.val);
            l->addr_type = desc.peer_id_addr.type;
        }
        l->connecting = 0;
        l->role = PEX_BT_ROLE_CENTRAL;
        l->handle = ev->connect.conn_handle;
        l->mtu = ble_att_mtu(l->handle);
        after_connect(l);
        return 0;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
        link_t *l = link_by_handle(ev->disconnect.conn.conn_handle);
        if (!l) return 0;
        uint8_t addr[6];
        memcpy(addr, l->addr, 6);
        int up = !l->connecting;
        int li = link_index(l);
        int was_periph = (l->role == PEX_BT_ROLE_PERIPHERAL);
        link_clear(l);
        gatts_on_disconnect(addr, li);
        if (was_periph) adv_on_periph_disconnect();
        if (up) emit(addr, PEX_BT_LINK_DOWN, -1, NULL, 0, ev->disconnect.reason & 0xff);
        else emit(addr, PEX_BT_FAILED, -1, NULL, 0, ev->disconnect.reason & 0xff);
        int mtu_stage = MTU_IDLE;
        taskENTER_CRITICAL(&s_mux);
#if CONFIG_BTGW_BLE_GATT_SMP
        if (s_smp.conn == ev->disconnect.conn.conn_handle) {
            s_smp.rx_len = 0;
            s_smp.rx_want = 0;
            s_smp.ready = 0;
        }
#endif
        if (s_ws.conn == ev->disconnect.conn.conn_handle) {
            s_ws.rx_len = 0;
            s_ws.ready_lines = 0;
        }
        if (s_mtu_req.active && addr_is(addr, s_mtu_req.addr)) {
            mtu_stage = s_mtu_req.stage;
            if (mtu_stage == MTU_WAIT_DISC) {
                s_mtu_req.stage = MTU_WAIT_DELAY;
                s_mtu_req.next_ms = pex_port_ms() + 150u;
            }
        }
        taskEXIT_CRITICAL(&s_mux);
        if (mtu_stage == MTU_DIRECT) {
            mtu_req_finish("failed", 0, false, "Disconnected during MTU exchange");
        } else if (mtu_stage == MTU_RECONNECTING) {
            mtu_req_finish("failed", 0, false, "Disconnected before MTU negotiation completed");
        }
        return 0;
    }
    case BLE_GAP_EVENT_SUBSCRIBE: {
        link_t *l = link_by_handle(ev->subscribe.conn_handle);
        if (!l) return 0;
        /* When a central connects and enables Service Changed (0x2A05) indications
         * (via CCCD write or bonded restore), schedule a one-shot Service Changed
         * indication covering all services after GAP/GATT (0x1800/0x1801). This
         * prompts caching stacks like Linux BlueZ to re-verify our live GATT DB on
         * every connection so stale cached service lists never linger. */
        if (l->role == PEX_BT_ROLE_PERIPHERAL && ev->subscribe.cur_indicate) {
            uint16_t sc_val = 0;
            if (ble_gatts_find_chr(BLE_UUID16_DECLARE(0x1801),
                                   BLE_UUID16_DECLARE(0x2A05),
                                   NULL, &sc_val) == 0 &&
                sc_val && ev->subscribe.attr_handle == sc_val) {
                taskENTER_CRITICAL(&s_mux);
                if (!l->sc_connect_sent) {
                    l->sc_connect_sent = 1;
                    l->sc_connect_pending = 1;
                }
                taskEXIT_CRITICAL(&s_mux);
                return 0;
            }
        }
        int li = link_index(l);
        int slot = gatts_find_chr_by_handle(ev->subscribe.attr_handle);
        if (slot < 0) return 0;
        uint8_t mode = ev->subscribe.cur_indicate ? 2 : (ev->subscribe.cur_notify ? 1 : 0);
        int chr_id = -1;
        int is_sys = 0;
        taskENTER_CRITICAL(&s_mux);
        if (s_gchrs[slot].used) {
            s_gchrs[slot].subs[li] = mode;
            if (mode != 2) s_gchrs[slot].ind_busy[li] = 0;
            if (s_gchrs[slot].ws_role == 2) {
                if (mode) pipe_health_on_rx(&s_ws_health[li], pex_port_ms());
                else pipe_health_reset(&s_ws_health[li]);
            }
            chr_id = s_gchrs[slot].id;
            is_sys = (s_gchrs[slot].smp || s_gchrs[slot].ws_role) ? 1 : 0;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (chr_id >= 0 && !is_sys) emit(l->addr, PEX_BT_LOCAL_SUB, chr_id, NULL, 0, (int)mode);
        return 0;
    }
    case BLE_GAP_EVENT_NOTIFY_TX: {
        if (!ev->notify_tx.indication) return 0;
        if (ev->notify_tx.status == 0) return 0; /* sent; awaiting ATT confirmation */
        link_t *l = link_by_handle(ev->notify_tx.conn_handle);
        int slot = gatts_find_chr_by_handle(ev->notify_tx.attr_handle);
        if (!l || slot < 0) return 0;
        int li = link_index(l);
        int chr_id = -1;
        taskENTER_CRITICAL(&s_mux);
        if (s_gchrs[slot].used) {
            s_gchrs[slot].ind_busy[li] = 0;
            chr_id = s_gchrs[slot].id;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (chr_id >= 0) {
            int st = (ev->notify_tx.status == BLE_HS_EDONE) ? 0 : (ev->notify_tx.status & 0xff);
            emit(l->addr, PEX_BT_LOCAL_IND_DONE, chr_id, NULL, 0, st);
        }
        return 0;
    }
    case BLE_GAP_EVENT_MTU: {
        link_t *l = link_by_handle(ev->mtu.conn_handle);
        if (l && ev->mtu.value >= 23) l->mtu = ev->mtu.value;
        return 0;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
        link_t *l = link_by_handle(ev->notify_rx.conn_handle);
        if (!l) return 0;
        int chr = -1;
        for (int i = 0; i < l->nchr; i++) {
            if (l->chr[i].val_h == ev->notify_rx.attr_handle) { chr = i; break; }
        }
        uint8_t buf[QDATA];
        uint16_t n = 0;
        if (ev->notify_rx.om) {
            if (OS_MBUF_PKTLEN(ev->notify_rx.om) > sizeof buf) s_trunc++;
            ble_hs_mbuf_to_flat(ev->notify_rx.om, buf, sizeof buf, &n);
        }
        emit(l->addr, ev->notify_rx.indication ? PEX_BT_INDICATE : PEX_BT_NOTIFY, chr, buf, n, 0);
        return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        link_t *l = link_by_handle(ev->enc_change.conn_handle);
        if (!l) return 0;
        if (l->disc == DISC_SEC) {
            if (ev->enc_change.status == 0) start_discover(l);
            else fail_link(l);
        }
        if (l->wait_sec) {
            l->wait_sec = 0;
            if (ev->enc_change.status == 0) {
                int rc = issue_op(l);
                if (rc) complete_op(l, (rc & 0xff) << 8, NULL, 0);
            } else {
                complete_op(l, (ev->enc_change.status & 0xff) << 8, NULL, 0);
            }
        }
        /* A stored LTK encrypts without a pairing complete event. A missing
         * peer key fails here; the poll deletes the bond and pairs again. */
        if (l->had_bond && !l->asked) {
            if (ev->enc_change.status == 0) {
                l->had_bond = 0;
                emit(l->addr, PEX_BT_BONDED, -1, NULL, 0, 0);
            } else {
                l->rekey = 1;
            }
        }
        return 0;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        link_t *l = link_by_handle(ev->passkey.conn_handle);
        if (!l) return 0;
        l->asked = 1;
        l->io_action = ev->passkey.params.action;
        l->io_disp_pin_valid = 0;
        l->io_numcmp = ev->passkey.params.numcmp;
        if (s_policy == POL_NEVER) {
            l->refuse = 1;
            emit(l->addr, PEX_BT_PAIR_FAIL, -1, NULL, 0, 0);
            return 0;
        }
        if (l->io_action == BLE_SM_IOACT_INPUT) {
            emit(l->addr, PEX_BT_PASSKEY, -1, NULL, 0, 0);
        } else if (l->io_action == BLE_SM_IOACT_DISP) {
            emit(l->addr, PEX_BT_PASSKEY_DISP, -1, NULL, 0, 0);
        } else if (l->io_action == BLE_SM_IOACT_NUMCMP) {
            uint32_t num = l->io_numcmp;
            emit(l->addr, PEX_BT_CONFIRM, -1, &num, (uint16_t)sizeof num, 0);
        }
        return 0;
    }
    case BLE_GAP_EVENT_PARING_COMPLETE: {
        link_t *l = link_by_handle(ev->pairing_complete.conn_handle);
        if (!l) return 0;
        if (l->wait_sec && ev->pairing_complete.status != 0) {
            l->wait_sec = 0;
            complete_op(l, (ev->pairing_complete.status & 0xff) << 8, NULL, 0);
        }
        if (ev->pairing_complete.status == 0 && s_policy == POL_NEVER) {
            l->drop = 1;
            emit(l->addr, PEX_BT_PAIR_FAIL, -1, NULL, 0, 0);
        } else if (ev->pairing_complete.status == 0) {
            /* NimBLE completes Just Works without a passkey action. */
            if (!l->asked) emit(l->addr, PEX_BT_JUST_WORKS, -1, NULL, 0, 0);
            emit(l->addr, PEX_BT_BONDED, -1, NULL, 0, 0);
        } else {
            emit(l->addr, PEX_BT_PAIR_FAIL, -1, NULL, 0, ev->pairing_complete.status & 0xff);
        }
        l->asked = 0;
        l->io_action = 0;
        return 0;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        if (s_policy == POL_NEVER) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc) == 0) {
            s_store_pass = 1;
            ble_store_util_delete_peer(&desc.peer_id_addr);
            s_store_pass = 0;
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    default:
        return 0;
    }
}

static void apply_sm(void);

static void *cur_owner(void) {
    pex_mod_t *m = pex_self();
    return m ? (void *)m : GATTS_OWNER_HOST;
}

static uint16_t ms_to_adv_units(uint16_t ms) {
    uint32_t u = ((uint32_t)ms * 8u + 4u) / 5u;
    if (u < ADV_LO) u = ADV_LO;
    if (u > ADV_HI) u = ADV_HI;
    return (uint16_t)u;
}

static int s_last_conn_rc;
static int s_last_adv_rc;

static uint16_t pex_props_to_nimble(uint32_t p) {
    uint16_t f = (uint16_t)(p & 0x7fu);
    if (p & (PEX_GATT_READ_ENC  | PEX_GATT_READ_BOND))  f |= BLE_GATT_CHR_F_READ_ENC;
    if (p & (PEX_GATT_WRITE_ENC | PEX_GATT_WRITE_BOND)) f |= BLE_GATT_CHR_F_WRITE_ENC;
    if (p & PEX_GATT_READ_AUTH)  f |= BLE_GATT_CHR_F_READ_AUTHEN;
    if (p & PEX_GATT_WRITE_AUTH) f |= BLE_GATT_CHR_F_WRITE_AUTHEN;
    return f;
}

static const char *active_gap_name(void) {
    if (s_custom_name[0]) return s_custom_name;
    const char *hn = mdns_adv_hostname();
    return (hn && hn[0]) ? hn : "btgw";
}

const char *ble_pex_disc_mode_name(ble_disc_mode_t mode) {
    switch (mode) {
    case BLE_DISC_ALWAYS:      return "always";
    case BLE_DISC_WIFI:        return "wifi";
    case BLE_DISC_WIREGUARD:   return "wireguard";
    case BLE_DISC_RECENT_BOOT: return "recent_boot";
    case BLE_DISC_NEVER:
    default:                   return "never";
    }
}

bool ble_pex_disc_mode_parse(const char *str, ble_disc_mode_t *out) {
    if (!str || !out) return false;
    if (strcmp(str, "never") == 0)       { *out = BLE_DISC_NEVER;       return true; }
    if (strcmp(str, "always") == 0)      { *out = BLE_DISC_ALWAYS;      return true; }
    if (strcmp(str, "wifi") == 0)        { *out = BLE_DISC_WIFI;        return true; }
    if (strcmp(str, "wireguard") == 0)   { *out = BLE_DISC_WIREGUARD;   return true; }
    if (strcmp(str, "recent_boot") == 0) { *out = BLE_DISC_RECENT_BOOT; return true; }
    return false;
}

static void arm_boot_timer(uint32_t now) {
    s_boot_deadline_ms = now + s_boot_timeout_s * 1000u;
    s_boot_armed = true;
}

static bool policy_allows_layer3(uint32_t now) {
    switch (s_disc_mode) {
    case BLE_DISC_NEVER:
        return false;
    case BLE_DISC_ALWAYS:
        return true;
    case BLE_DISC_WIFI:
        return launch_esp_wifi_up();
    case BLE_DISC_WIREGUARD:
        return wg_is_confirmed();
    case BLE_DISC_RECENT_BOOT:
        if (!s_boot_armed) arm_boot_timer(now);
        if (s_periph_links > 0) {
            s_boot_deadline_ms = now + s_boot_timeout_s * 1000u;
            return true;
        }
        return (int32_t)(s_boot_deadline_ms - now) > 0;
    default:
        return false;
    }
}

static void adv_on_periph_connect(void) {
    taskENTER_CRITICAL(&s_mux);
    s_periph_links++;
    if (s_disc_mode == BLE_DISC_RECENT_BOOT) {
        arm_boot_timer(pex_port_ms());
    }
    if (s_l2.want && !(s_l2.flags & PEX_ADV_AUTO_RESTART)) {
        s_l2.want = false;
    }
    s_adv_dirty = true;
    taskEXIT_CRITICAL(&s_mux);
}

static void adv_on_periph_disconnect(void) {
    taskENTER_CRITICAL(&s_mux);
    if (s_periph_links > 0) s_periph_links--;
    if (s_disc_mode == BLE_DISC_RECENT_BOOT) {
        arm_boot_timer(pex_port_ms());
    }
    s_adv_dirty = true;
    taskEXIT_CRITICAL(&s_mux);
}

static int collect_u128_list(const uint8_t *ptrs[ADV_SVC_MAX + 2]) {
    int n = 0;
#if CONFIG_BTGW_BLE_GATT_SMP
    if (s_smp_enabled && s_smp_svc_live) {
        ptrs[n++] = SMP_UUID128_LE;
    }
#endif
    if (s_ws_enabled && s_ws_svc_live) {
        ptrs[n++] = NUS_UUID128_LE;
    }
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (!s_adv_svcs[i].used || !s_adv_svcs[i].is_128) continue;
        bool dup = false;
        for (int k = 0; k < n; k++) {
            if (memcmp(ptrs[k], s_adv_svcs[i].u128, 16) == 0) { dup = true; break; }
        }
        if (!dup && n < ADV_SVC_MAX + 2) ptrs[n++] = s_adv_svcs[i].u128;
    }
    return n;
}

static void build_layer3_payloads(uint8_t adv[31], uint8_t *adv_len,
                                  uint8_t scan[31], uint8_t *scan_len) {
    uint8_t al = 0, sl = 0;
    adv[al++] = 2;
    adv[al++] = 0x01; /* Flags */
    adv[al++] = 0x06; /* LE General Discoverable | BR/EDR Not Supported */

    /* Pack any 16-bit advertised service UUIDs into ADV. */
    uint16_t u16s[ADV_SVC_MAX];
    int nu16 = 0;
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (!s_adv_svcs[i].used || s_adv_svcs[i].is_128) continue;
        bool dup = false;
        for (int k = 0; k < nu16; k++) if (u16s[k] == s_adv_svcs[i].u16) { dup = true; break; }
        if (!dup) u16s[nu16++] = s_adv_svcs[i].u16;
    }
    if (nu16 > 0) {
        int fit = (31 - al - 2) / 2;
        if (fit > nu16) fit = nu16;
        if (fit > 0) {
            adv[al++] = (uint8_t)(1 + fit * 2);
            adv[al++] = (fit == nu16) ? 0x03 : 0x02;
            for (int i = 0; i < fit; i++) {
                adv[al++] = (uint8_t)(u16s[i] & 0xFFu);
                adv[al++] = (uint8_t)(u16s[i] >> 8);
            }
        }
    }

    const char *nm = active_gap_name();
    size_t nlen = strlen(nm);
    ble_svc_gap_device_name_set(nm);
    snprintf(s_adv_last_name, sizeof s_adv_last_name, "%.31s", nm);

    /* Include name in ADV if room (at least 3 chars). */
    bool name_in_adv = false;
    if (nlen > 0 && al + 2 < 31) {
        size_t avail = (size_t)(31 - al - 2);
        if (avail >= nlen) {
            adv[al++] = (uint8_t)(nlen + 1);
            adv[al++] = 0x09; /* Complete Local Name */
            memcpy(adv + al, nm, nlen);
            al = (uint8_t)(al + nlen);
            name_in_adv = true;
        } else if (avail >= 4) {
            adv[al++] = (uint8_t)(avail + 1);
            adv[al++] = 0x08; /* Shortened Local Name */
            memcpy(adv + al, nm, avail);
            al = (uint8_t)(al + avail);
            name_in_adv = true;
        }
    }

    /* ScanRsp: rotated 128-bit UUID (18 B) + Complete Local Name if room. */
    const uint8_t *u128s[ADV_SVC_MAX + 2];
    int nu128 = collect_u128_list(u128s);
    if (nu128 > 0) {
        int idx = s_rot_idx % nu128;
        scan[sl++] = 17;
        scan[sl++] = (nu128 == 1) ? 0x07 : 0x06; /* Complete / Incomplete 128-bit UUID */
        memcpy(scan + sl, u128s[idx], 16);
        sl = (uint8_t)(sl + 16);
    }
    if ((!name_in_adv || (nlen > 0 && sl + 2 + nlen <= 31)) && nlen > 0 && sl + 2 < 31) {
        size_t avail = (size_t)(31 - sl - 2);
        size_t put = nlen <= avail ? nlen : avail;
        scan[sl++] = (uint8_t)(put + 1);
        scan[sl++] = (put == nlen) ? 0x09 : 0x08;
        memcpy(scan + sl, nm, put);
        sl = (uint8_t)(sl + put);
    }

    *adv_len = al;
    *scan_len = sl;
}

static int periph_state_flags(void) {
    int f = (int)PEX_BT_PERIPH_SUPPORTED;
    if (!s_l2.hold && policy_allows_layer3(pex_port_ms())) f |= (int)PEX_BT_PERIPH_ENABLED;
    if (s_synced && ble_gap_adv_active() != 0) f |= (int)PEX_BT_PERIPH_ADV;
#if CONFIG_BTGW_BLE_GATT_SMP
    if (s_smp_enabled) f |= (int)PEX_BT_PERIPH_SMP;
#endif
    return f;
}

static void notify_periph_state_if_changed(void) {
    int f = periph_state_flags();
    if (f == s_last_periph_flags && s_disc_mode == s_last_periph_mode) return;
    s_last_periph_flags = f;
    s_last_periph_mode = s_disc_mode;
    const char *m = ble_pex_disc_mode_name(s_disc_mode);
    emit(NULL, PEX_BT_PERIPH_STATE, -1, m, (uint16_t)strlen(m), f);
}

static int adv_eval(bool force) {
    static const uint8_t empty = 0;
    if (!s_synced) {
        notify_periph_state_if_changed();
        return PEX_OK;
    }
    uint32_t now = pex_port_ms();

    /* Layer 1 transient beacon expiration. */
    if (s_beacon.active && (int32_t)(now - s_beacon.end_ms) >= 0) {
        s_beacon.active = false;
        force = true;
    }

    /* Layer 3 128-bit UUID rotation & hostname change check. */
    if (!s_beacon.active && !(s_l2.want && !s_l2.hold)) {
        const uint8_t *u128s[ADV_SVC_MAX + 2];
        int nu128 = collect_u128_list(u128s);
        if (nu128 > 1 && (uint32_t)(now - s_rot_ms) >= ADV_ROTATE_MS) {
            s_rot_idx = (s_rot_idx + 1) % nu128;
            s_rot_ms = now;
            force = true;
        }
        if (strcmp(s_adv_last_name, active_gap_name()) != 0) {
            force = true;
        }
    }

    uint8_t want_layer = 0;
    if (s_beacon.active) {
        want_layer = 1;
    } else if (s_l2.want && !s_l2.hold) {
        bool conn = (s_l2.flags & PEX_ADV_CONNECTABLE) != 0;
        if (!conn || (!link_connecting() && free_link_exists())) {
            want_layer = 2;
        }
    } else if (!s_l2.hold && policy_allows_layer3(now) && !link_connecting() && free_link_exists()) {
        want_layer = 3;
    }

    bool active_now = ble_gap_adv_active() != 0;
    if (want_layer == 0) {
        if (active_now) ble_gap_adv_stop();
        s_adv_layer_live = 0;
        s_adv_dirty = false;
        notify_periph_state_if_changed();
        return PEX_OK;
    }

    if (!force && !s_adv_dirty && active_now && s_adv_layer_live == want_layer) {
        notify_periph_state_if_changed();
        return PEX_OK;
    }

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof p);
    uint8_t adv_buf[31], scan_buf[31];
    uint8_t alen = 0, slen = 0;

    if (want_layer == 1) {
        alen = s_beacon.len;
        if (alen) memcpy(adv_buf, s_beacon.data, alen);
        p.conn_mode = BLE_GAP_CONN_MODE_NON;
        p.disc_mode = BLE_GAP_DISC_MODE_NON;
        p.itvl_min = s_beacon.interval_units;
        p.itvl_max = s_beacon.interval_units;
    } else if (want_layer == 2) {
        if (s_l2.adv_len) {
            alen = s_l2.adv_len;
            memcpy(adv_buf, s_l2.adv, alen);
            slen = s_l2.rsp_len;
            if (slen) memcpy(scan_buf, s_l2.rsp, slen);
        } else {
            build_layer3_payloads(adv_buf, &alen, scan_buf, &slen);
        }
        bool conn = (s_l2.flags & PEX_ADV_CONNECTABLE) != 0;
        p.conn_mode = conn ? BLE_GAP_CONN_MODE_UND : BLE_GAP_CONN_MODE_NON;
        p.disc_mode = conn ? BLE_GAP_DISC_MODE_GEN : BLE_GAP_DISC_MODE_NON;
        p.itvl_min = s_l2.imin;
        p.itvl_max = s_l2.imax;
    } else {
        build_layer3_payloads(adv_buf, &alen, scan_buf, &slen);
        p.conn_mode = BLE_GAP_CONN_MODE_UND;
        p.disc_mode = BLE_GAP_DISC_MODE_GEN;
        if (s_int_ov.active) {
            p.itvl_min = s_int_ov.min_units;
            p.itvl_max = s_int_ov.max_units;
        } else {
            uint16_t u = ms_to_adv_units(s_def_adv_int_ms);
            p.itvl_min = u;
            p.itvl_max = u;
        }
    }

    uint8_t own = s_own ? s_own : BLE_OWN_ADDR_PUBLIC;
    bool params_same = active_now &&
                       s_adv_layer_live == want_layer &&
                       s_adv_live_conn_mode == p.conn_mode &&
                       s_adv_live_disc_mode == p.disc_mode &&
                       s_adv_live_imin == p.itvl_min &&
                       s_adv_live_imax == p.itvl_max &&
                       s_adv_live_own == own;
    bool data_same = params_same &&
                     s_adv_last_adv_len == alen &&
                     s_adv_last_scan_len == slen &&
                     (alen == 0 || memcmp(s_adv_last_adv, adv_buf, alen) == 0) &&
                     (slen == 0 || memcmp(s_adv_last_scan, scan_buf, slen) == 0);
    if (data_same) {
        s_adv_dirty = false;
        notify_periph_state_if_changed();
        return PEX_OK;
    }

    /* Update ADV/ScanRsp payloads in-place without stopping advertising when
     * only the payload changed (e.g., 128-bit UUID rotation or PEX service
     * advertisement), avoiding controller stop/start churn on active links. */
    bool need_restart = !params_same;
    if (active_now && need_restart) ble_gap_adv_stop();

    int rc = ble_gap_adv_set_data(alen ? adv_buf : &empty, alen);
    if (rc && !need_restart) {
        ble_gap_adv_stop();
        need_restart = true;
        rc = ble_gap_adv_set_data(alen ? adv_buf : &empty, alen);
    }
    if (rc) {
        s_last_adv_rc = rc;
        ESP_LOGW(TAG, "ble_gap_adv_set_data rc=%d (len=%u)", rc, (unsigned)alen);
        return nim_rc(rc);
    }
    if (p.conn_mode != BLE_GAP_CONN_MODE_NON || slen > 0) {
        rc = ble_gap_adv_rsp_set_data(slen ? scan_buf : &empty, slen);
        if (rc && !need_restart && p.conn_mode != BLE_GAP_CONN_MODE_NON) {
            ble_gap_adv_stop();
            need_restart = true;
            rc = ble_gap_adv_rsp_set_data(slen ? scan_buf : &empty, slen);
        }
        if (rc && p.conn_mode != BLE_GAP_CONN_MODE_NON) {
            s_last_adv_rc = rc;
            ESP_LOGW(TAG, "ble_gap_adv_rsp_set_data rc=%d (len=%u)", rc, (unsigned)slen);
            return nim_rc(rc);
        }
    }

    if (need_restart) {
        rc = ble_gap_adv_start(own, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
        if (rc != 0 && rc != BLE_HS_EALREADY) {
            s_last_adv_rc = rc;
            ESP_LOGW(TAG, "ble_gap_adv_start rc=%d (layer=%u conn=%u)", rc, (unsigned)want_layer, (unsigned)p.conn_mode);
            s_adv_layer_live = 0;
            notify_periph_state_if_changed();
            return nim_rc(rc);
        }
    }

    s_last_adv_rc = 0;
    s_adv_layer_live = want_layer;
    s_adv_live_conn_mode = p.conn_mode;
    s_adv_live_disc_mode = p.disc_mode;
    s_adv_live_imin = p.itvl_min;
    s_adv_live_imax = p.itvl_max;
    s_adv_live_own = own;
    s_adv_last_adv_len = alen;
    s_adv_last_scan_len = slen;
    if (alen) memcpy(s_adv_last_adv, adv_buf, alen);
    if (slen) memcpy(s_adv_last_scan, scan_buf, slen);
    s_adv_dirty = false;
    notify_periph_state_if_changed();
    return PEX_OK;
}

static void on_sync(void) {
    if (s_rnd_valid) {
        if (ble_hs_id_set_rnd(s_rnd_le) == 0) s_own = BLE_OWN_ADDR_RANDOM;
    } else {
        ble_hs_util_ensure_addr(0);
        ble_hs_id_infer_auto(0, &s_own);
    }
    apply_sm();
    ble_att_set_preferred_mtu(s_pref_mtu);
    s_synced = 1;
#if CONFIG_BTGW_BLE_GATT_SMP
    if (s_smp_enabled && !s_smp_svc_live) {
        gatts_apply_smp(true);
    }
#endif
    if (s_ws_enabled && !s_ws_svc_live) {
        gatts_apply_ws(true);
    }
    s_adv_dirty = true;
    adv_eval(true);
}
static void on_reset(int reason) {
    s_synced = 0;
    s_adv_layer_live = 0;
    ESP_LOGW(TAG, "host reset reason=%d", reason);
}

static int store_read(int obj_type, const union ble_store_key *key, union ble_store_value *val) {
    int pad = s_policy == POL_NEVER && !s_store_pass &&
              (obj_type == BLE_STORE_OBJ_TYPE_OUR_SEC || obj_type == BLE_STORE_OBJ_TYPE_PEER_SEC) &&
              ble_addr_cmp(&key->sec.peer_addr, BLE_ADDR_ANY) == 0;
    int rc = s_orig_read ? s_orig_read(obj_type, key, val) : BLE_HS_ENOENT;
    if (pad && rc == BLE_HS_ENOENT && key->sec.idx < CONFIG_BT_NIMBLE_MAX_BONDS) {
        memset(val, 0, sizeof *val);
        return 0;
    }
    return rc;
}
static int store_status(struct ble_store_status_event *event, void *arg) {
    if (s_policy == POL_NEVER &&
        (event->event_code == BLE_STORE_EVENT_FULL || event->event_code == BLE_STORE_EVENT_OVERFLOW)) {
        return BLE_HS_ENOMEM;
    }
    if (s_orig_status) return s_orig_status(event, arg);
    return ble_store_util_status_rr(event, arg);
}

static void apply_sm(void) {
    ble_hs_cfg.sm_io_cap = s_io;
    ble_hs_cfg.sm_mitm = s_mitm ? 1 : 0;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 0;
    /* 1 rejects a peripheral Pairing Request before Just Works can run.
     * 2 and above drop notifications from an unencrypted peer. */
    ble_hs_cfg.sm_sec_lvl = s_policy == POL_NEVER ? 1 : 0;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
}

static int gatts_find_chr_by_handle(uint16_t handle) {
    if (!handle) return -1;
    for (int i = 0; i < GATTS_CHRS; i++) {
        if (s_gchrs[i].used && s_gchrs[i].val_handle == handle) return i;
    }
    return -1;
}

static int gatts_find_chr_by_id(int id) {
    if (id < 0) return -1;
    for (int i = 0; i < GATTS_CHRS; i++) {
        if (s_gchrs[i].used && s_gchrs[i].id == id) return i;
    }
    return -1;
}

static void gatts_on_disconnect(const uint8_t addr[6], int link_idx) {
    if (link_idx < 0 || link_idx >= NLINK) return;
    taskENTER_CRITICAL(&s_mux);
    pipe_health_reset(&s_ws_health[link_idx]);
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < GATTS_CHRS; i++) {
        int was_sub = 0;
        int chr_id = -1;
        int is_sys = 0;
        taskENTER_CRITICAL(&s_mux);
        if (s_gchrs[i].used) {
            was_sub = s_gchrs[i].subs[link_idx] != 0;
            s_gchrs[i].subs[link_idx] = 0;
            s_gchrs[i].ind_busy[link_idx] = 0;
            chr_id = s_gchrs[i].id;
            is_sys = (s_gchrs[i].smp || s_gchrs[i].ws_role) ? 1 : 0;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (was_sub && chr_id >= 0 && !is_sys) {
            emit(addr, PEX_BT_LOCAL_SUB, chr_id, NULL, 0, 0);
        }
    }
}

/* Enforce per-characteristic PEX_GATT_*_BOND flags and global bond.policy=="always".
 * Returns 0 if permitted, BLE_ATT_ERR_INSUFFICIENT_AUTHEN (0x05) when peer is not
 * actively bonded (prompts Central to bond), or BLE_ATT_ERR_INSUFFICIENT_ENC (0x0F)
 * when peer already has a stored bond LTK but hasn't encrypted this session yet. */
static int gatts_check_bond_access(uint16_t conn, uint32_t chr_flags, int is_smp, int is_write) {
    if (is_smp) return 0;
    bool need_bond = (s_policy == POL_ALWAYS) ||
                     (is_write ? ((chr_flags & PEX_GATT_WRITE_BOND) != 0)
                               : ((chr_flags & PEX_GATT_READ_BOND) != 0));
    if (!need_bond) return 0;
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn, &desc) != 0) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (!desc.sec_state.encrypted) {
        struct ble_store_key_sec ks;
        struct ble_store_value_sec vs;
        memset(&ks, 0, sizeof ks);
        ks.peer_addr = desc.peer_id_addr;
        if (ble_store_read_peer_sec(&ks, &vs) == 0 && vs.ltk_present) {
            return BLE_ATT_ERR_INSUFFICIENT_ENC;
        }
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    }
    if (!desc.sec_state.bonded) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    return 0;
}

static int access_cb(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)attr;
    int slot = (int)(uintptr_t)arg;
    if (slot < 0 || slot >= GATTS_CHRS) return BLE_ATT_ERR_UNLIKELY;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        pex_gatt_read_fn rfn = NULL;
        void *rarg = NULL;
        void *rowner = NULL;
        int chr_id = -1;
        uint32_t cflags = 0;
        int is_smp = 0;
        uint16_t vlen = 0;
        uint8_t tmp[GATT_VAL];

        taskENTER_CRITICAL(&s_mux);
        if (!s_gchrs[slot].used) {
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_UNLIKELY;
        }
        rfn = s_gchrs[slot].read_fn;
        rarg = s_gchrs[slot].read_arg;
        rowner = s_gchrs[slot].owner;
        chr_id = s_gchrs[slot].id;
        cflags = s_gchrs[slot].flags;
        is_smp = s_gchrs[slot].smp;
        if (!rfn) {
            vlen = s_gchrs[slot].vlen;
            if (vlen > GATT_VAL) vlen = GATT_VAL;
            if (vlen) memcpy(tmp, s_gchrs[slot].val, vlen);
        }
        taskEXIT_CRITICAL(&s_mux);

        int berr = gatts_check_bond_access(conn, cflags, is_smp, 0);
        if (berr) return berr;

        if (!rfn) {
            /* NimBLE slices ctxt->offset automatically from the full value. */
            if (vlen && os_mbuf_append(ctxt->om, tmp, vlen) != 0)
                return BLE_ATT_ERR_INSUFFICIENT_RES;
            return 0;
        }

        /* On-demand read callback bridged to poll_task under pex_host_lock(). */
        if (!s_read_sem) return BLE_ATT_ERR_UNLIKELY;
        link_t *l = link_by_handle(conn);
        uint8_t paddr[6];
        memset(paddr, 0, sizeof paddr);
        if (l) memcpy(paddr, l->addr, 6);

        taskENTER_CRITICAL(&s_mux);
        if (s_read_req.pending) {
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_UNLIKELY;
        }
        memset(&s_read_req, 0, sizeof s_read_req);
        s_read_req.pending = 1;
        s_read_req.chr_id = chr_id;
        s_read_req.offset = 0; /* Full value; NimBLE handles Read Blob offset slicing */
        s_read_req.max_len = GATT_VAL;
        memcpy(s_read_req.addr, paddr, 6);
        s_read_req.mod = (rowner == GATTS_OWNER_HOST || rowner == GATTS_OWNER_SMP)
                         ? NULL : (pex_mod_t *)rowner;
        s_read_req.fn = rfn;
        s_read_req.arg = rarg;
        taskEXIT_CRITICAL(&s_mux);

        xSemaphoreTake(s_read_sem, 0); /* drain stale signal if any */
        BaseType_t got = xSemaphoreTake(s_read_sem, pdMS_TO_TICKS(500));

        int rc = -1, aborted = 0;
        uint16_t out_len = 0;
        taskENTER_CRITICAL(&s_mux);
        if (got == pdTRUE && s_read_req.done && !s_read_req.aborted) {
            rc = s_read_req.rc;
            out_len = s_read_req.out_len;
            if (out_len > GATT_VAL) out_len = GATT_VAL;
            if (out_len) memcpy(tmp, s_read_req.buf, out_len);
        } else {
            aborted = 1;
        }
        s_read_req.pending = 0;
        s_read_req.done = 0;
        taskEXIT_CRITICAL(&s_mux);

        if (aborted || rc < 0) return BLE_ATT_ERR_UNLIKELY;
        if (out_len && os_mbuf_append(ctxt->om, tmp, out_len) != 0)
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        return 0;
    }

    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return 0;
    {
        uint32_t cflags = 0;
        int is_smp_chk = 0;
        taskENTER_CRITICAL(&s_mux);
        if (!s_gchrs[slot].used) {
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_UNLIKELY;
        }
        cflags = s_gchrs[slot].flags;
        is_smp_chk = s_gchrs[slot].smp;
        taskEXIT_CRITICAL(&s_mux);
        int berr = gatts_check_bond_access(conn, cflags, is_smp_chk, 1);
        if (berr) return berr;
    }
    if (ctxt->offset) return BLE_ATT_ERR_INVALID_OFFSET;
    uint8_t buf[512];
    uint16_t n = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof buf, &n) != 0)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    int is_smp = 0;
    int ws_role = 0;
    int chr_id = -1;
    uint16_t vh = 0;
    taskENTER_CRITICAL(&s_mux);
    if (!s_gchrs[slot].used) {
        taskEXIT_CRITICAL(&s_mux);
        return BLE_ATT_ERR_UNLIKELY;
    }
    is_smp = s_gchrs[slot].smp;
    ws_role = s_gchrs[slot].ws_role;
    chr_id = s_gchrs[slot].id;
    vh = s_gchrs[slot].val_handle;
    if (ws_role == 1) {
        uint32_t now = pex_port_ms();
        for (int i = 0; i < NLINK; i++) {
            if (s_link[i].used && s_link[i].handle == conn) {
                pipe_health_on_rx(&s_ws_health[i], now);
                break;
            }
        }
        if (s_ws.rx_len > 0 && s_ws.ready_lines == 0 &&
            (s_ws.conn != conn || (uint32_t)(now - s_ws.rx_ms) > 5000u)) {
            s_ws.rx_len = 0;
        }
        if (s_ws.ready_lines > 0 && s_ws.conn != conn) {
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_UNLIKELY;
        }
        if ((size_t)s_ws.rx_len + (size_t)n >= sizeof(s_ws.rx)) {
            /* Drop a runaway unterminated line so the next valid command works immediately. */
            if (s_ws.ready_lines == 0) s_ws.rx_len = 0;
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        s_ws.conn = conn;
        s_ws.rx_ms = now;
        for (uint16_t k = 0; k < n; k++) {
            char ch = (char)buf[k];
            if (ch == '\r' || ch == '\0') continue;
            if (ch == '\n') {
                /* Skip empty leading newlines; keep one '\n' delimiter per line. */
                if (s_ws.rx_len == 0 || s_ws.rx[s_ws.rx_len - 1] == '\n') continue;
                s_ws.rx[s_ws.rx_len++] = '\n';
                s_ws.ready_lines++;
                continue;
            }
            s_ws.rx[s_ws.rx_len++] = ch;
        }
    } else if (!is_smp) {
        if (n > GATT_VAL) {
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        if (n) memcpy(s_gchrs[slot].val, buf, n);
        s_gchrs[slot].vlen = n;
    }
#if CONFIG_BTGW_BLE_GATT_SMP
    else {
        if (s_smp.ready) {
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_UNLIKELY;
        }
        uint32_t now = pex_port_ms();
        if (s_smp.rx_len > 0 && (s_smp.conn != conn || (uint32_t)(now - s_smp.rx_ms) > 5000u)) {
            s_smp.rx_len = 0;
            s_smp.rx_want = 0;
        }
        if (s_smp.rx_len == 0) {
            if (n < 8) {
                taskEXIT_CRITICAL(&s_mux);
                return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            }
            uint32_t body = ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
            uint32_t total = 8u + body;
            if (total > SMP_BUF) {
                taskEXIT_CRITICAL(&s_mux);
                return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
            }
            s_smp.rx_want = (uint16_t)total;
            s_smp.conn = conn;
            s_smp.handle = vh;
        }
        if ((uint32_t)s_smp.rx_len + (uint32_t)n > (uint32_t)s_smp.rx_want) {
            s_smp.rx_len = 0;
            s_smp.rx_want = 0;
            taskEXIT_CRITICAL(&s_mux);
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        if (n) memcpy(s_smp.rx + s_smp.rx_len, buf, n);
        s_smp.rx_len = (uint16_t)(s_smp.rx_len + n);
        s_smp.rx_ms = now;
        if (s_smp.rx_len == s_smp.rx_want) {
            s_smp.ready = 1;
        }
    }
#endif
    (void)vh;
    taskEXIT_CRITICAL(&s_mux);

    if (!is_smp && !ws_role) {
        link_t *l = link_by_handle(conn);
        uint8_t addr[6];
        memset(addr, 0, sizeof addr);
        if (l) memcpy(addr, l->addr, 6);
        uint16_t elen = n > QDATA ? QDATA : n;
        emit(addr, PEX_BT_LOCAL_WRITE, chr_id, buf, elen, 0);
    }
    return 0;
}

static void reserve_gatt(void) {
    static ble_uuid16_t su[GATTS_SVCS];
    static ble_uuid16_t cu[GATTS_SVCS][CHR_MAX];
    static struct ble_gatt_chr_def cd[GATTS_SVCS][CHR_MAX + 1];
    static struct ble_gatt_svc_def sd[GATTS_SVCS + 1];
    memset(sd, 0, sizeof sd);
    memset(cd, 0, sizeof cd);
    for (int i = 0; i < GATTS_SVCS; i++) {
        su[i] = (ble_uuid16_t)BLE_UUID16_INIT((uint16_t)(0xFFF0 + i));
        int nc = (i == SVC_MAX) ? 1 : (i == SVC_MAX + 1) ? 2 : CHR_MAX;
        for (int j = 0; j < nc; j++) {
            cu[i][j] = (ble_uuid16_t)BLE_UUID16_INIT((uint16_t)(0xFF00 + i * 16 + j));
            cd[i][j].uuid = &cu[i][j].u;
            cd[i][j].access_cb = access_cb;
            cd[i][j].flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
                             BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY |
                             BLE_GATT_CHR_F_INDICATE;
        }
        sd[i].type = BLE_GATT_SVC_TYPE_PRIMARY;
        sd[i].uuid = &su[i].u;
        sd[i].characteristics = cd[i];
    }
    int rc = ble_gatts_count_cfg(sd);
    if (rc) ESP_LOGW(TAG, "gatt reserve %d", rc);
}

static void gatts_record_svc_range(gatts_svc_t *sv) {
    uint16_t sh = 0;
    if (ble_gatts_find_svc(&sv->uuid.u, &sh) == 0 && sh) {
        sv->start_handle = sh;
    }
    uint16_t eh = sh;
    for (int j = 0; j < sv->nchr; j++) {
        int cs = sv->chr_slots[j];
        if (cs >= 0 && cs < GATTS_CHRS && s_gchrs[cs].used) {
            uint16_t vh = s_gchrs[cs].val_handle;
            if (vh) {
                uint16_t ce = (s_gchrs[cs].flags & (0x10u | 0x20u)) ? (uint16_t)(vh + 1u) : vh;
                if (ce > eh) eh = ce;
            }
        }
    }
    sv->end_handle = eh;
}

static bool gatts_remove_owner_range(void *owner, uint16_t *lo_out, uint16_t *hi_out, int *ops_out) {
    if (!owner) return false;
    if (s_stage.active && s_stage.owner == owner) {
        s_stage.active = false;
    }
    bool changed = false;
    for (int i = 0; i < GATTS_SVCS; i++) {
        if (!s_gsvcs[i].used || s_gsvcs[i].owner != owner) continue;
        uint16_t sh = s_gsvcs[i].start_handle;
        uint16_t eh = s_gsvcs[i].end_handle;
        if (sh && eh) {
            if (lo_out && (*lo_out == 0 || sh < *lo_out)) *lo_out = sh;
            if (hi_out && eh > *hi_out) *hi_out = eh;
        }
        if (s_synced) {
            ble_gatts_delete_svc(&s_gsvcs[i].uuid.u);
            if (ops_out) (*ops_out)++;
        }
        taskENTER_CRITICAL(&s_mux);
        for (int j = 0; j < s_gsvcs[i].nchr; j++) {
            int cs = s_gsvcs[i].chr_slots[j];
            if (cs >= 0 && cs < GATTS_CHRS) memset(&s_gchrs[cs], 0, sizeof s_gchrs[cs]);
        }
        memset(&s_gsvcs[i], 0, sizeof s_gsvcs[i]);
        taskEXIT_CRITICAL(&s_mux);
        changed = true;
    }
    return changed;
}

static bool gatts_remove_owner(void *owner) {
    uint16_t lo = 0, hi = 0;
    int ops = 0;
    bool changed = gatts_remove_owner_range(owner, &lo, &hi, &ops);
    if (s_synced && ops > 1 && lo && hi >= lo) {
        ble_svc_gatt_changed(lo, hi);
    }
    return changed;
}

static bool gatts_owner_conflict_uuid(void *skip_owner, const ble_uuid_t *u, bool check_svc, bool check_chr) {
    if (check_svc) {
        for (int i = 0; i < GATTS_SVCS; i++) {
            if (s_gsvcs[i].used && s_gsvcs[i].owner != skip_owner &&
                ble_uuid_cmp(u, &s_gsvcs[i].uuid.u) == 0) {
                return true;
            }
        }
    }
    if (check_chr) {
        for (int i = 0; i < GATTS_CHRS; i++) {
            if (s_gchrs[i].used && s_gchrs[i].owner != skip_owner &&
                ble_uuid_cmp(u, &s_gchrs[i].uuid.u) == 0) {
                return true;
            }
        }
    }
    return false;
}

#if CONFIG_BTGW_BLE_GATT_SMP
static int gatts_apply_smp(bool enable) {
    if (!enable) {
        gatts_remove_owner(GATTS_OWNER_SMP);
        s_smp_svc_live = false;
        return PEX_OK;
    }
    if (s_smp_svc_live) return PEX_OK;
    if (!s_synced) return PEX_OK;

    ble_uuid_any_t su, cu;
    if (parse_uuid(SMP_SVC, &su) != 0 || parse_uuid(SMP_CHR, &cu) != 0) return PEX_EINVAL;

    if (gatts_owner_conflict_uuid(GATTS_OWNER_SMP, &su.u, true, false)) {
        set_rej(PEX_GATT_REJ_SVC_EXISTS, "cannot enable system MCUmgr SMP: service UUID in use by another owner");
        return PEX_EEXIST;
    }
    if (gatts_owner_conflict_uuid(GATTS_OWNER_SMP, &cu.u, false, true)) {
        set_rej(PEX_GATT_REJ_CHR_EXISTS, "cannot enable system MCUmgr SMP: characteristic UUID in use by another owner");
        return PEX_EEXIST;
    }

    int sv = -1, cs = -1;
    for (int i = 0; i < GATTS_SVCS; i++) if (!s_gsvcs[i].used) { sv = i; break; }
    for (int i = 0; i < GATTS_CHRS; i++) if (!s_gchrs[i].used) { cs = i; break; }
    if (sv < 0 || cs < 0) {
        set_rej(PEX_GATT_REJ_FULL, "GATT service/characteristic table full");
        return PEX_ENOMEM;
    }

    memset(&s_gsvcs[sv], 0, sizeof s_gsvcs[sv]);
    memset(&s_gchrs[cs], 0, sizeof s_gchrs[cs]);

    s_gchrs[cs].used = true;
    s_gchrs[cs].owner = GATTS_OWNER_SMP;
    s_gchrs[cs].id = s_next_chr_id++;
    s_gchrs[cs].uuid = cu;
    s_gchrs[cs].flags = 0x04 | 0x08 | 0x10; /* WRITE_NO_RSP | WRITE | NOTIFY */
    s_gchrs[cs].smp = 1;

    s_gsvcs[sv].used = true;
    s_gsvcs[sv].owner = GATTS_OWNER_SMP;
    s_gsvcs[sv].uuid = su;
    s_gsvcs[sv].nchr = 1;
    s_gsvcs[sv].chr_slots[0] = cs;
    s_gsvcs[sv].chr_defs[0].uuid = &s_gchrs[cs].uuid.u;
    s_gsvcs[sv].chr_defs[0].access_cb = access_cb;
    s_gsvcs[sv].chr_defs[0].arg = (void *)(uintptr_t)cs;
    s_gsvcs[sv].chr_defs[0].flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_NOTIFY;
    s_gsvcs[sv].chr_defs[0].val_handle = &s_gchrs[cs].val_handle;

    s_gsvcs[sv].svc_def[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    s_gsvcs[sv].svc_def[0].uuid = &s_gsvcs[sv].uuid.u;
    s_gsvcs[sv].svc_def[0].characteristics = s_gsvcs[sv].chr_defs;

    int rc = ble_gatts_add_dynamic_svcs(s_gsvcs[sv].svc_def);
    if (rc != 0) {
        ESP_LOGW(TAG, "system SMP gatt add %d", rc);
        memset(&s_gsvcs[sv], 0, sizeof s_gsvcs[sv]);
        memset(&s_gchrs[cs], 0, sizeof s_gchrs[cs]);
        set_rej(rc == BLE_HS_ENOMEM ? PEX_GATT_REJ_FULL : PEX_GATT_REJ_INVALID,
                "failed to register system MCUmgr SMP GATT service");
        return rc == BLE_HS_ENOMEM ? PEX_ENOMEM : PEX_EINVAL;
    }
    gatts_record_svc_range(&s_gsvcs[sv]);
    s_smp_svc_live = true;
    set_rej(PEX_GATT_REJ_NONE, NULL);
    ESP_LOGI(TAG, "system MCUmgr BLE SMP enabled (handle=%u)", (unsigned)s_gchrs[cs].val_handle);
    return PEX_OK;
}
#endif

static int gatts_apply_ws(bool enable) {
    if (!enable) {
        gatts_remove_owner(GATTS_OWNER_WS);
        s_ws_svc_live = false;
        s_ws_tx_slot = -1;
        return PEX_OK;
    }
    if (s_ws_svc_live) return PEX_OK;
    if (!s_synced) return PEX_OK;

    ble_uuid_any_t su, ru, tu;
    if (parse_uuid(NUS_SVC, &su) != 0 || parse_uuid(NUS_RX, &ru) != 0 || parse_uuid(NUS_TX, &tu) != 0)
        return PEX_EINVAL;

    if (gatts_owner_conflict_uuid(GATTS_OWNER_WS, &su.u, true, false)) {
        set_rej(PEX_GATT_REJ_SVC_EXISTS, "cannot enable system BLE-WS (NUS): service UUID in use by another owner");
        return PEX_EEXIST;
    }
    if (gatts_owner_conflict_uuid(GATTS_OWNER_WS, &ru.u, false, true) ||
        gatts_owner_conflict_uuid(GATTS_OWNER_WS, &tu.u, false, true)) {
        set_rej(PEX_GATT_REJ_CHR_EXISTS, "cannot enable system BLE-WS (NUS): characteristic UUID in use by another owner");
        return PEX_EEXIST;
    }

    int sv = -1, rx = -1, tx = -1;
    for (int i = 0; i < GATTS_SVCS; i++) if (!s_gsvcs[i].used) { sv = i; break; }
    for (int i = 0; i < GATTS_CHRS; i++) {
        if (!s_gchrs[i].used) {
            if (rx < 0) rx = i;
            else { tx = i; break; }
        }
    }
    if (sv < 0 || rx < 0 || tx < 0) {
        set_rej(PEX_GATT_REJ_FULL, "GATT service/characteristic table full");
        return PEX_ENOMEM;
    }

    memset(&s_gsvcs[sv], 0, sizeof s_gsvcs[sv]);
    memset(&s_gchrs[rx], 0, sizeof s_gchrs[rx]);
    memset(&s_gchrs[tx], 0, sizeof s_gchrs[tx]);

    s_gchrs[rx].used = true;
    s_gchrs[rx].owner = GATTS_OWNER_WS;
    s_gchrs[rx].id = s_next_chr_id++;
    s_gchrs[rx].uuid = ru;
    s_gchrs[rx].flags = 0x04 | 0x08; /* WRITE_NO_RSP | WRITE */
    s_gchrs[rx].ws_role = 1;

    s_gchrs[tx].used = true;
    s_gchrs[tx].owner = GATTS_OWNER_WS;
    s_gchrs[tx].id = s_next_chr_id++;
    s_gchrs[tx].uuid = tu;
    s_gchrs[tx].flags = 0x10; /* NOTIFY */
    s_gchrs[tx].ws_role = 2;

    s_gsvcs[sv].used = true;
    s_gsvcs[sv].owner = GATTS_OWNER_WS;
    s_gsvcs[sv].uuid = su;
    s_gsvcs[sv].nchr = 2;
    s_gsvcs[sv].chr_slots[0] = rx;
    s_gsvcs[sv].chr_slots[1] = tx;

    s_gsvcs[sv].chr_defs[0].uuid = &s_gchrs[rx].uuid.u;
    s_gsvcs[sv].chr_defs[0].access_cb = access_cb;
    s_gsvcs[sv].chr_defs[0].arg = (void *)(uintptr_t)rx;
    s_gsvcs[sv].chr_defs[0].flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP;
    s_gsvcs[sv].chr_defs[0].val_handle = &s_gchrs[rx].val_handle;

    s_gsvcs[sv].chr_defs[1].uuid = &s_gchrs[tx].uuid.u;
    s_gsvcs[sv].chr_defs[1].access_cb = access_cb;
    s_gsvcs[sv].chr_defs[1].arg = (void *)(uintptr_t)tx;
    s_gsvcs[sv].chr_defs[1].flags = BLE_GATT_CHR_F_NOTIFY;
    s_gsvcs[sv].chr_defs[1].val_handle = &s_gchrs[tx].val_handle;

    s_gsvcs[sv].svc_def[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    s_gsvcs[sv].svc_def[0].uuid = &s_gsvcs[sv].uuid.u;
    s_gsvcs[sv].svc_def[0].characteristics = s_gsvcs[sv].chr_defs;

    int rc = ble_gatts_add_dynamic_svcs(s_gsvcs[sv].svc_def);
    if (rc != 0) {
        ESP_LOGW(TAG, "system NUS BLE-WS gatt add %d", rc);
        memset(&s_gsvcs[sv], 0, sizeof s_gsvcs[sv]);
        memset(&s_gchrs[rx], 0, sizeof s_gchrs[rx]);
        memset(&s_gchrs[tx], 0, sizeof s_gchrs[tx]);
        set_rej(rc == BLE_HS_ENOMEM ? PEX_GATT_REJ_FULL : PEX_GATT_REJ_INVALID,
                "failed to register system BLE-WS (NUS) GATT service");
        return rc == BLE_HS_ENOMEM ? PEX_ENOMEM : PEX_EINVAL;
    }
    gatts_record_svc_range(&s_gsvcs[sv]);
    s_ws_tx_slot = tx;
    s_ws_svc_live = true;
    set_rej(PEX_GATT_REJ_NONE, NULL);
    ESP_LOGI(TAG, "system NUS BLE-WS enabled (rx=%u tx=%u)",
             (unsigned)s_gchrs[rx].val_handle, (unsigned)s_gchrs[tx].val_handle);
    return PEX_OK;
}

static int gatts_commit_owner(void *owner) {
    if (!s_synced) return PEX_ESTATE;
    if (!s_stage.active || s_stage.owner != owner) return PEX_EINVAL;
    for (int i = 0; i < s_stage.nsvc; i++) {
        if (s_stage.svc[i].nchr == 0) return PEX_EINVAL;
    }

    /* Count capacity available once this owner's old services are removed. */
    int other_svcs = 0, other_chrs = 0;
    for (int i = 0; i < GATTS_SVCS; i++) if (s_gsvcs[i].used && s_gsvcs[i].owner != owner) other_svcs++;
    for (int i = 0; i < GATTS_CHRS; i++) if (s_gchrs[i].used && s_gchrs[i].owner != owner) other_chrs++;
    int need_chrs = 0;
    for (int i = 0; i < s_stage.nsvc; i++) need_chrs += s_stage.svc[i].nchr;
    if (other_svcs + s_stage.nsvc > GATTS_SVCS || other_chrs + need_chrs > GATTS_CHRS) {
        return PEX_ENOMEM;
    }

    /* Replace only this owner's services (System SMP/NUS and other PEX modules untouched). */
    uint16_t chg_lo = 0, chg_hi = 0;
    int chg_ops = 0;
    gatts_remove_owner_range(owner, &chg_lo, &chg_hi, &chg_ops);
    s_stage.active = false;
    if (s_stage.nsvc == 0) {
        if (chg_ops > 1 && chg_lo && chg_hi >= chg_lo) ble_svc_gatt_changed(chg_lo, chg_hi);
        return PEX_OK;
    }

    for (int i = 0; i < s_stage.nsvc; i++) {
        int sv = -1;
        for (int k = 0; k < GATTS_SVCS; k++) if (!s_gsvcs[k].used) { sv = k; break; }
        if (sv < 0) { gatts_remove_owner(owner); return PEX_ENOMEM; }

        memset(&s_gsvcs[sv], 0, sizeof s_gsvcs[sv]);
        s_gsvcs[sv].used = true;
        s_gsvcs[sv].owner = owner;
        s_gsvcs[sv].uuid = s_stage.svc[i].uuid;
        s_gsvcs[sv].nchr = (uint8_t)s_stage.svc[i].nchr;

        for (int j = 0; j < s_stage.svc[i].nchr; j++) {
            int cs = -1;
            for (int k = 0; k < GATTS_CHRS; k++) if (!s_gchrs[k].used) { cs = k; break; }
            if (cs < 0) { gatts_remove_owner(owner); return PEX_ENOMEM; }

            const stage_chr_t *sc = &s_stage.svc[i].chr[j];
            memset(&s_gchrs[cs], 0, sizeof s_gchrs[cs]);
            s_gchrs[cs].used = true;
            s_gchrs[cs].owner = owner;
            s_gchrs[cs].id = sc->id;
            s_gchrs[cs].uuid = sc->uuid;
            s_gchrs[cs].flags = sc->flags;
            s_gchrs[cs].smp = 0;
            s_gchrs[cs].vlen = sc->vlen;
            if (sc->vlen) memcpy(s_gchrs[cs].val, s_stage.blob + sc->voff, sc->vlen);

            s_gsvcs[sv].chr_slots[j] = cs;
            s_gsvcs[sv].chr_defs[j].uuid = &s_gchrs[cs].uuid.u;
            s_gsvcs[sv].chr_defs[j].access_cb = access_cb;
            s_gsvcs[sv].chr_defs[j].arg = (void *)(uintptr_t)cs;
            s_gsvcs[sv].chr_defs[j].flags = pex_props_to_nimble(sc->flags);
            s_gsvcs[sv].chr_defs[j].val_handle = &s_gchrs[cs].val_handle;
        }
        s_gsvcs[sv].svc_def[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
        s_gsvcs[sv].svc_def[0].uuid = &s_gsvcs[sv].uuid.u;
        s_gsvcs[sv].svc_def[0].characteristics = s_gsvcs[sv].chr_defs;

        int rc = ble_gatts_add_dynamic_svcs(s_gsvcs[sv].svc_def);
        if (rc != 0) {
            ESP_LOGW(TAG, "gatt add %d", rc);
            gatts_remove_owner(owner);
            return rc == BLE_HS_ENOMEM ? PEX_ENOMEM : PEX_EINVAL;
        }
        gatts_record_svc_range(&s_gsvcs[sv]);
        chg_ops++;
        if (s_gsvcs[sv].start_handle && s_gsvcs[sv].end_handle) {
            if (chg_lo == 0 || s_gsvcs[sv].start_handle < chg_lo) chg_lo = s_gsvcs[sv].start_handle;
            if (s_gsvcs[sv].end_handle > chg_hi) chg_hi = s_gsvcs[sv].end_handle;
        }
    }
    /* If multiple deletes/adds ran in this commit, send one consolidated Service
     * Changed indication spanning all modified handles (above untouched system
     * services) so connected peers re-discover without dropping the link. */
    if (chg_ops > 1 && chg_lo && chg_hi >= chg_lo) {
        ble_svc_gatt_changed(chg_lo, chg_hi);
    }
    return PEX_OK;
}

static void host_task(void *arg) {
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static link_t *connected(const uint8_t *addr);
static int connect_with_type(const uint8_t *addr, uint8_t at, int web);

static void bt_cfg_load(void) {
    char buf[640];
    size_t got = 0;
    if (fs_read_file(BT_CFG_PATH, buf, sizeof buf - 1, &got) != 0 || got == 0) {
        if (s_disc_mode == BLE_DISC_RECENT_BOOT) arm_boot_timer(pex_port_ms());
        return;
    }
    buf[got] = 0;
    char io[24];
    if (pex_json_str(buf, "io_capability", io, sizeof io)) {
        for (size_t i = 0; i < sizeof IO_NAMES / sizeof IO_NAMES[0]; i++) {
            if (strcmp(IO_NAMES[i].name, io) == 0) {
                s_io = IO_NAMES[i].cap;
                break;
            }
        }
    }
    int b = 0;
    if (pex_json_bool(buf, "mitm", &b)) s_mitm = b != 0;
    int64_t mtu = 0;
    if (pex_json_int(buf, "max_mtu", &mtu) && mtu >= BLE_MTU_MIN && mtu <= BLE_MTU_CEILING) {
        s_pref_mtu = (uint16_t)mtu;
        s_saved_mtu = (uint16_t)mtu;
    }
    int64_t iv = 0;
    if (pex_json_int(buf, "ble_boot_timeout_s", &iv) &&
        iv >= (int64_t)BLE_BOOT_TIMEOUT_MIN_S && iv <= (int64_t)BLE_BOOT_TIMEOUT_MAX_S) {
        s_boot_timeout_s = (uint32_t)iv;
    }
    if (pex_json_int(buf, "ble_adv_interval_ms", &iv) &&
        iv >= (int64_t)BLE_ADV_INT_MIN_MS && iv <= (int64_t)BLE_ADV_INT_MAX_MS) {
        s_def_adv_int_ms = (uint16_t)iv;
    }
    ble_scan_rate_t sr = s_scan_rate;
    if (pex_json_int(buf, "scan_idle_interval_ms", &iv) && iv >= 30 && iv <= 2000) sr.idle_interval_ms = (uint16_t)iv;
    if (pex_json_int(buf, "scan_idle_window_ms", &iv) && iv >= 10 && iv <= 2000)   sr.idle_window_ms   = (uint16_t)iv;
    if (pex_json_int(buf, "scan_conn_interval_ms", &iv) && iv >= 30 && iv <= 2000) sr.conn_interval_ms = (uint16_t)iv;
    if (pex_json_int(buf, "scan_conn_window_ms", &iv) && iv >= 10 && iv <= 2000)   sr.conn_window_ms   = (uint16_t)iv;
    if (pex_json_int(buf, "connect_retries", &iv) && iv >= 0 && iv <= 5)           sr.connect_retries  = (uint8_t)iv;
    if (sr.idle_window_ms > sr.idle_interval_ms) sr.idle_window_ms = sr.idle_interval_ms;
    if (sr.conn_window_ms > sr.conn_interval_ms) sr.conn_window_ms = sr.conn_interval_ms;
    ble_pex_scan_rate_set(&sr);
    char mode_s[24];
    ble_disc_mode_t m;
    if (pex_json_str(buf, "ble_disc_mode", mode_s, sizeof mode_s) &&
        ble_pex_disc_mode_parse(mode_s, &m)) {
#if !CONFIG_BTGW_WIREGUARD
        s_disc_mode = (m == BLE_DISC_WIREGUARD) ? BLE_DISC_NEVER : m;
#else
        s_disc_mode = m;
#endif
    } else if (pex_json_bool(buf, "ble_discoverable", &b)) {
        s_disc_mode = b ? BLE_DISC_ALWAYS : BLE_DISC_NEVER;
    }
#if CONFIG_BTGW_BLE_GATT_SMP
    if (pex_json_bool(buf, "ble_smp", &b)) {
        s_smp_enabled = b != 0;
    }
#endif
    if (pex_json_bool(buf, "ble_ws", &b)) {
        s_ws_enabled = b != 0;
    }
    if (s_disc_mode == BLE_DISC_RECENT_BOOT) {
        arm_boot_timer(pex_port_ms());
    }
    ESP_LOGI(TAG, "cfg/bt.json: io=%s mitm=%d mtu=%u disc_mode=%s boot_s=%lu adv_ms=%u smp=%d ws=%d",
             ble_pex_io_name(), s_mitm, (unsigned)s_pref_mtu,
             ble_pex_disc_mode_name(s_disc_mode), (unsigned long)s_boot_timeout_s,
             (unsigned)s_def_adv_int_ms, ble_pex_smp_enabled() ? 1 : 0, s_ws_enabled ? 1 : 0);
}

int ble_pex_cfg_save(void) {
    char buf[544];
    int n = snprintf(buf, sizeof buf,
        "{\"max_mtu\":%u,\"io_capability\":\"%s\",\"mitm\":%s,"
        "\"scan_idle_interval_ms\":%u,\"scan_idle_window_ms\":%u,"
        "\"scan_conn_interval_ms\":%u,\"scan_conn_window_ms\":%u,\"connect_retries\":%u,"
        "\"ble_discoverable\":%s,\"ble_disc_mode\":\"%s\","
        "\"ble_boot_timeout_s\":%lu,\"ble_adv_interval_ms\":%u,\"ble_smp\":%s,\"ble_ws\":%s}\n",
        (unsigned)s_saved_mtu, ble_pex_io_name(),
        s_mitm ? "true" : "false",
        (unsigned)s_scan_rate.idle_interval_ms, (unsigned)s_scan_rate.idle_window_ms,
        (unsigned)s_scan_rate.conn_interval_ms, (unsigned)s_scan_rate.conn_window_ms,
        (unsigned)s_scan_rate.connect_retries,
        ble_pex_is_discoverable() ? "true" : "false",
        ble_pex_disc_mode_name(s_disc_mode),
        (unsigned long)s_boot_timeout_s,
        (unsigned)s_def_adv_int_ms,
        ble_pex_smp_enabled() ? "true" : "false",
        s_ws_enabled ? "true" : "false");
    if (n <= 0 || (size_t)n >= sizeof buf) return PEX_ENOMEM;
    return fs_write_file(BT_CFG_PATH, buf, (size_t)n) == 0 ? PEX_OK : PEX_EIO;
}

void ble_pex_start(void) {
    if (!s_read_sem) s_read_sem = xSemaphoreCreateBinary();
    bt_cfg_load();
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init %d", (int)err);
        return;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    apply_sm();
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(active_gap_name());
    reserve_gatt();
    ble_store_config_init();
    s_orig_read = ble_hs_cfg.store_read_cb;
    s_orig_status = ble_hs_cfg.store_status_cb;
    ble_hs_cfg.store_read_cb = store_read;
    ble_hs_cfg.store_status_cb = store_status;
    apply_sm();
    nimble_port_freertos_init(host_task);
    ESP_LOGI(TAG, "NimBLE central and peripheral");
}

static void gatts_send_connect_service_changed(uint16_t conn_handle) {
    uint16_t sc_val = 0, csf_val = 0;
    if (ble_gatts_find_chr(BLE_UUID16_DECLARE(0x1801),
                           BLE_UUID16_DECLARE(0x2A05),
                           NULL, &sc_val) != 0 || !sc_val) {
        return;
    }
    /* Start right after the static GATT service (0x1801) so GAP/GATT stay intact
     * while SMP, NUS, and any PEX services are re-discovered by the central. */
    uint16_t start_h = 0x0001u;
    if (ble_gatts_find_chr(BLE_UUID16_DECLARE(0x1801),
                           BLE_UUID16_DECLARE(0x2B29),
                           NULL, &csf_val) == 0 && csf_val > sc_val) {
        start_h = (uint16_t)(csf_val + 1u);
    } else if ((uint32_t)sc_val + 2u <= 0xFFFFu) {
        start_h = (uint16_t)(sc_val + 2u);
    }
    uint8_t range[4] = {
        (uint8_t)(start_h & 0xFFu), (uint8_t)(start_h >> 8), 0xFFu, 0xFFu
    };
    struct os_mbuf *om = ble_hs_mbuf_from_flat(range, sizeof range);
    if (!om) return;
    int rc = ble_gatts_indicate_custom(conn_handle, sc_val, om);
    if (rc != 0) {
        ESP_LOGD(TAG, "connect Service Changed indicate failed: rc=%d", rc);
    }
}

void ble_pex_poll(void) {
    /* Say when notifications were lost, at most every 5 s. */
    if ((s_dropped != s_dropped_seen || s_trunc != s_trunc_seen) && pex_port_ms() - s_loss_ms >= 5000u) {
        ESP_LOGW(TAG, "notifications lost: %u dropped (queue %d), %u cut to %d bytes",
                 (unsigned)(s_dropped - s_dropped_seen), QDEPTH, (unsigned)(s_trunc - s_trunc_seen), QDATA);
        s_dropped_seen = s_dropped;
        s_trunc_seen = s_trunc;
        s_loss_ms = pex_port_ms();
    }
    /* The poll task has a few kilobytes of stack. These buffers used to sit
     * on that stack. launch.now can re-enter from the HTTP task; skip then. */
    static int busy;
    static uint8_t data[QDATA];
    static qent_t copy;
    static listener_t snap[LISTENERS];
    static ble_mtu_result_t mtu_res;
    static sec_ev_t sec_copy;
    if (busy) return;
    busy = 1;

    /* Send any deferred per-connection Service Changed indications (one-shot per
     * peripheral link after the central enables 0x2A05 indications). */
    for (int i = 0; i < NLINK; i++) {
        uint16_t ch = 0xFFFFu;
        taskENTER_CRITICAL(&s_mux);
        if (s_link[i].used && s_link[i].role == PEX_BT_ROLE_PERIPHERAL &&
            s_link[i].sc_connect_pending) {
            s_link[i].sc_connect_pending = 0;
            ch = s_link[i].handle;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (ch != 0xFFFFu) gatts_send_connect_service_changed(ch);
    }

    /* Service any pending on-demand GATT read callback FIRST (before any NimBLE
     * calls) so nimble_host unblocks quickly with zero lock-inversion risk. */
    {
        int have_rd = 0;
        pex_mod_t *rmod = NULL;
        pex_gatt_read_fn rfn = NULL;
        void *rarg = NULL;
        pex_gatt_read_t rreq;
        memset(&rreq, 0, sizeof rreq);
        taskENTER_CRITICAL(&s_mux);
        if (s_read_req.pending && !s_read_req.done && !s_read_req.aborted) {
            have_rd = 1;
            rmod = s_read_req.mod;
            rfn = s_read_req.fn;
            rarg = s_read_req.arg;
            memcpy(rreq.addr, s_read_req.addr, 6);
            rreq.chr = (int16_t)s_read_req.chr_id;
            rreq.offset = s_read_req.offset;
            rreq.max_len = s_read_req.max_len;
            rreq.out = s_read_req.buf;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (have_rd && rfn) {
            int rrc;
            if (!rmod) {
                rrc = rfn(rarg, &rreq);
            } else {
                rrc = pex_call(rmod, (uint32_t)(uintptr_t)rfn,
                               (uint32_t)(uintptr_t)rarg,
                               (uint32_t)(uintptr_t)&rreq, 0, 0);
            }
            uint16_t out_len = 0;
            if (rrc >= 0) {
                out_len = (uint16_t)rrc;
                if (out_len > rreq.max_len) out_len = rreq.max_len;
            }
            taskENTER_CRITICAL(&s_mux);
            s_read_req.rc = rrc < 0 ? rrc : 0;
            s_read_req.out_len = out_len;
            s_read_req.done = 1;
            taskEXIT_CRITICAL(&s_mux);
            if (s_read_sem) xSemaphoreGive(s_read_sem);
        }
    }
    for (int i = 0; i < NLINK; i++) {
        link_t *l = &s_link[i];
        if (!l->used) continue;
        if (l->rekey) {
            l->rekey = 0;
            l->had_bond = 0;
            ble_addr_t a;
            a.type = l->addr_type;
            addr_to_le(a.val, l->addr);
            s_store_pass = 1;
            ble_store_util_delete_peer(&a);
            s_store_pass = 0;
            if (s_policy != POL_NEVER && !l->connecting) {
                int rc = ble_gap_security_initiate(l->handle);
                if (rc && rc != BLE_HS_EALREADY)
                    emit(l->addr, PEX_BT_PAIR_FAIL, -1, NULL, 0, rc & 0xff);
            }
        }
        if (l->refuse) {
            l->refuse = 0;
            if (!l->connecting) ble_gap_terminate(l->handle, BLE_ERR_REM_USER_CONN_TERM);
        }
        if (l->drop) {
            l->drop = 0;
            ble_addr_t a;
            a.type = l->addr_type;
            addr_to_le(a.val, l->addr);
            s_store_pass = 1;
            ble_gap_unpair(&a);
            s_store_pass = 0;
            if (!l->connecting) ble_gap_terminate(l->handle, BLE_ERR_REM_USER_CONN_TERM);
        }
    }

    /* Drive live ATT MTU renegotiation timers (reconnect delay & timeout). */
    {
        uint32_t now = pex_port_ms();
        int do_reconn = 0, do_timeout = 0, was_direct = 0;
        uint8_t raddr[6], rtype = 0;
        int rweb = 0;
        uint16_t rwant = 0;
        taskENTER_CRITICAL(&s_mux);
        if (s_mtu_req.active) {
            if (s_mtu_req.stage == MTU_WAIT_DELAY && (int32_t)(now - s_mtu_req.next_ms) >= 0) {
                do_reconn = 1;
                memcpy(raddr, s_mtu_req.addr, 6);
                rtype = s_mtu_req.addr_type;
                rweb = s_mtu_req.was_web;
                rwant = s_mtu_req.want_mtu;
            }
            if ((int32_t)(now - s_mtu_req.deadline_ms) >= 0) {
                do_timeout = 1;
                was_direct = (s_mtu_req.stage == MTU_DIRECT);
            }
        }
        taskEXIT_CRITICAL(&s_mux);
        if (do_reconn && !do_timeout && !any_busy()) {
            taskENTER_CRITICAL(&s_mux);
            if (s_mtu_req.active && s_mtu_req.stage == MTU_WAIT_DELAY) {
                s_mtu_req.stage = MTU_RECONNECTING;
            }
            taskEXIT_CRITICAL(&s_mux);
            ble_att_set_preferred_mtu(rwant);
            int rc = connect_with_type(raddr, rtype, rweb);
            if (rc != PEX_EPENDING && rc != PEX_OK) {
                taskENTER_CRITICAL(&s_mux);
                if (s_mtu_req.active && s_mtu_req.stage == MTU_RECONNECTING) {
                    s_mtu_req.stage = MTU_WAIT_DELAY;
                }
                taskEXIT_CRITICAL(&s_mux);
            }
        }
        if (do_timeout) {
            mtu_req_finish("failed", 0, false,
                           was_direct ? "Timed out waiting for MTU exchange"
                                      : "Timed out waiting for device to reconnect");
        }
    }

    adv_eval(false);

    for (;;) {
        taskENTER_CRITICAL(&s_mux);
        if (!s_q || s_qtail == s_qhead) { taskEXIT_CRITICAL(&s_mux); break; }
        copy = s_q[s_qtail++ % QDEPTH];
        memcpy(snap, s_l, sizeof snap);
        taskEXIT_CRITICAL(&s_mux);
        unsigned ncopy = copy.ev.len > QDATA ? QDATA : copy.ev.len;
        memcpy(data, copy.data, ncopy);
        pex_bt_event_t ev = copy.ev;
        ev.data = data;
        static const uint8_t zero[6];
        for (int i = 0; i < LISTENERS; i++) {
            if (!snap[i].fn) continue;
            if (!snap[i].any && memcmp(snap[i].addr, ev.addr, 6) != 0 && memcmp(ev.addr, zero, 6) != 0) continue;
            /* pex_self() is NULL on the poll task, so a host listener has no
             * module. pex_call rejects that. Call the function directly. */
            if (!snap[i].mod)
                snap[i].fn(snap[i].arg, &ev);
            else
                pex_call(snap[i].mod, (uint32_t)(uintptr_t)snap[i].fn,
                         (uint32_t)(uintptr_t)snap[i].arg, (uint32_t)(uintptr_t)&ev, 0, 0);
        }
        /* For BLE_SM_IOACT_DISP, NimBLE expects the app to choose and inject a
         * 6-digit passkey. If no listener (e.g. role_hw) injected one above,
         * pick a random 6-digit passkey now and notify ble_web to display it. */
        if (ev.kind == PEX_BT_PASSKEY_DISP) {
            link_t *l = connected(ev.addr);
            if (l && l->io_action == BLE_SM_IOACT_DISP) {
                uint32_t pin = esp_random() % 1000000u;
                struct ble_sm_io io;
                memset(&io, 0, sizeof io);
                io.action = BLE_SM_IOACT_DISP;
                io.passkey = pin;
                if (ble_sm_inject_io(l->handle, &io) == 0) {
                    l->io_action = 0;
                    l->io_numcmp = pin;
                    if (s_sec_cb) s_sec_cb(ev.addr, BLE_SEC_CB_DISP, pin, NULL);
                }
            } else if (l && l->io_disp_pin_valid) {
                uint32_t pin = l->io_numcmp;
                l->io_disp_pin_valid = 0;
                if (s_sec_cb) s_sec_cb(ev.addr, BLE_SEC_CB_DISP, pin, NULL);
            }
        }
    }

    for (;;) {
        int have = 0;
        taskENTER_CRITICAL(&s_mux);
        if (s_secq_tail != s_secq_head) {
            sec_copy = s_secq[s_secq_tail++ % SECQ_DEPTH];
            have = 1;
        }
        taskEXIT_CRITICAL(&s_mux);
        if (!have) break;
        if (s_sec_cb) s_sec_cb(sec_copy.addr, sec_copy.kind, sec_copy.value, sec_copy.detail);
    }

    int have_mtu = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_mtu_done_pending) {
        mtu_res = s_mtu_done;
        s_mtu_done_pending = 0;
        have_mtu = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (have_mtu && s_mtu_cb) s_mtu_cb(&mtu_res);

    busy = 0;
}

static void adv_unload_owner(void *owner) {
    if (!owner) return;
    bool changed = false;
    if (s_l2.owner == owner) {
        s_l2.owner = NULL;
        s_l2.want = false;
        s_l2.hold = false;
        s_l2.adv_len = 0;
        s_l2.rsp_len = 0;
        changed = true;
    }
    if (s_int_ov.active && s_int_ov.owner == owner) {
        s_int_ov.active = false;
        s_int_ov.owner = NULL;
        changed = true;
    }
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (s_adv_svcs[i].used && s_adv_svcs[i].owner == owner) {
            memset(&s_adv_svcs[i], 0, sizeof s_adv_svcs[i]);
            changed = true;
        }
    }
    if (changed) {
        s_adv_dirty = true;
        adv_eval(true);
    }
}

void ble_pex_unload(pex_mod_t *m) {
    int wake_rd = 0;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < LISTENERS; i++) {
        if (s_l[i].fn && s_l[i].mod == m) memset(&s_l[i], 0, sizeof s_l[i]);
    }
    /* A link its module left open is nobody's: the web may use it. */
    for (int i = 0; i < NLINK; i++) {
        if (s_link[i].used && s_link[i].owner == m) s_link[i].owner = NULL;
    }
    if (s_read_req.pending && s_read_req.mod == m) {
        s_read_req.aborted = 1;
        s_read_req.done = 1;
        wake_rd = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (wake_rd && s_read_sem) xSemaphoreGive(s_read_sem);
    if (m) {
        gatts_remove_owner((void *)m);
        adv_unload_owner((void *)m);
    }
}

int pex_bt_listen(const uint8_t *addr, pex_bt_fn fn, void *arg) {
    if (!fn) return PEX_EINVAL;
    taskENTER_CRITICAL(&s_mux);
    int id = PEX_ENOMEM;
    for (int i = 0; i < LISTENERS; i++) {
        if (!s_l[i].fn) {
            s_l[i].id = s_next++;
            s_l[i].mod = pex_self();
            s_l[i].fn = fn;
            s_l[i].arg = arg;
            s_l[i].any = addr == NULL;
            if (addr) memcpy(s_l[i].addr, addr, 6);
            id = s_l[i].id;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return id;
}

int pex_bt_unlisten(int id) {
    int rc = PEX_ENOENT;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < LISTENERS; i++) {
        if (s_l[i].fn && s_l[i].id == id && s_l[i].mod == pex_self()) {
            memset(&s_l[i], 0, sizeof s_l[i]);
            rc = PEX_OK;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return rc;
}

/* The radio layer under the shared scan scheduler (src/pex/pex_scan_sched.c),
 * which owns pex_bt_scan, pex_bt_scan_periodic and the quiet slots, as on the
 * RP2350. A start restarts the scan with the new parameters. Only f->active
 * is applied; the web page and pex_bt_devices filter. */
static uint32_t s_scan_gen;

bool le_scan_start(const le_scan_filter_t *f, uint32_t duration_ms) {
    if (!s_synced) return false;
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
    int active = f ? f->active : 1;
    struct ble_gap_disc_params p;
    memset(&p, 0, sizeof p);
    bool any_up = false;
    for (int i = 0; i < NLINK; i++) {
        if (s_link[i].used && !s_link[i].connecting) { any_up = true; break; }
    }
    uint16_t itvl_ms = any_up ? s_scan_rate.conn_interval_ms : s_scan_rate.idle_interval_ms;
    uint16_t win_ms  = any_up ? s_scan_rate.conn_window_ms   : s_scan_rate.idle_window_ms;
    p.itvl = ms_to_ble_units(itvl_ms);
    p.window = ms_to_ble_units(win_ms);
    if (p.window > p.itvl) p.window = p.itvl;
    p.passive = active ? 0 : 1;
    p.filter_duplicates = 0;
    int32_t dur = duration_ms == 0 ? BLE_HS_FOREVER : (int32_t)duration_ms;
    uint8_t own = s_own ? s_own : BLE_OWN_ADDR_PUBLIC;
    if (ble_gap_disc(own, dur, &p, gap_event, NULL) != 0) return false;
    s_scan_gen++;
    if (!s_scan_gen) s_scan_gen = 1;
    return true;
}
void le_scan_stop(void) {
    if (s_synced && ble_gap_disc_active()) ble_gap_disc_cancel();
}
bool le_scanning(void) { return s_synced && ble_gap_disc_active(); }
uint32_t le_scan_gen(void) { return s_scan_gen; }
bool le_bringup_busy(void) { return any_busy() != 0; }

int pex_bt_devices(pex_bt_dev_t *out, uint32_t max, const char *name_prefix, const char *uuid128) {
    if (max && !out) return PEX_EINVAL;
    uint32_t now = pex_port_ms();
    size_t pl = name_prefix ? strlen(name_prefix) : 0;
    uint32_t n = 0;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_nscan && n < max; i++) {
        scan_t *d = &s_scan[i];
        int rules = pl || (uuid128 && *uuid128);
        int match = !rules;
        if (pl && d->name[0] && strncmp(d->name, name_prefix, pl) == 0) match = 1;
        if (!match && uuid128 && *uuid128) {
            char u[40];
            for (int j = 0; j < d->n_uuid128 && !match; j++) {
                const uint8_t *b = d->uuid128[j];
                snprintf(u, sizeof u,
                         "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                         b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                         b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
                if (strcasecmp(u, uuid128) == 0) match = 1;
            }
        }
        if (!match) continue;
        pex_bt_dev_t *o = &out[n++];
        memset(o, 0, sizeof *o);
        memcpy(o->addr, d->addr, 6);
        o->addr_type = d->addr_type;
        o->rssi = d->rssi;
        snprintf(o->name, sizeof o->name, "%s", d->name);
        o->connectable = d->connectable;
        o->n_uuid16 = d->n_uuid16;
        memcpy(o->uuid16, d->uuid16, sizeof(uint16_t) * d->n_uuid16);
        o->mfg_len = d->mfg_len;
        memcpy(o->mfg, d->mfg, d->mfg_len);
        o->age_ms = now - d->last_ms;
        link_t *l = link_by_addr(d->addr);
        o->connected = l && !l->connecting;
    }
    taskEXIT_CRITICAL(&s_mux);
    return (int)n;
}

int pex_bt_uuids128(const uint8_t *addr, char (*out)[37], int max) {
    if (!addr) return PEX_EINVAL;
    taskENTER_CRITICAL(&s_mux);
    scan_t *d = NULL;
    for (int i = 0; i < s_nscan; i++) if (addr_is(s_scan[i].addr, addr)) { d = &s_scan[i]; break; }
    if (!d) { taskEXIT_CRITICAL(&s_mux); return PEX_ENOENT; }
    int n = d->n_uuid128;
    if (max < 0) max = 0;
    if (n > max) n = max;
    for (int i = 0; i < n && out; i++) {
        const uint8_t *b = d->uuid128[i];
        snprintf(out[i], 37,
                 "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                 b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
                 b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    }
    int total = d->n_uuid128;
    taskEXIT_CRITICAL(&s_mux);
    (void)total;
    return n;
}

static int connect_with_type(const uint8_t *addr, uint8_t at, int web) {
    if (!addr) return PEX_EINVAL;
    if (!s_synced) return PEX_ESTATE;
    link_t *have = link_by_addr(addr);
    if (have && have->web && pex_self()) return PEX_EBUSY;
    if (have && !have->connecting) return PEX_OK;
    if (any_busy()) return PEX_EBUSY;
    if (ble_gap_disc_active()) ble_gap_disc_cancel();
    if (ble_gap_adv_active()) {
        ble_gap_adv_stop();
        s_adv_layer_live = 0;
        s_adv_dirty = true;
    }
    link_t *l = NULL;
    for (int i = 0; i < NLINK; i++) if (!s_link[i].used) { l = &s_link[i]; break; }
    if (!l) return PEX_EBUSY;
    memset(l, 0, sizeof *l);
    l->used = 1;
    l->connecting = 1;
    l->web = web ? 1 : 0;
    l->owner = web ? NULL : pex_self();
    memcpy(l->addr, addr, 6);
    l->addr_type = at;
    ble_addr_t peer;
    peer.type = at;
    addr_to_le(peer.val, addr);
    struct ble_gap_conn_params cp;
    memset(&cp, 0, sizeof cp);
    cp.scan_itvl = ms_to_ble_units(s_scan_rate.idle_interval_ms);
    cp.scan_window = ms_to_ble_units(s_scan_rate.idle_window_ms);
    if (cp.scan_window > cp.scan_itvl) cp.scan_window = cp.scan_itvl;
    cp.itvl_min = BLE_GAP_INITIAL_CONN_ITVL_MIN;
    cp.itvl_max = BLE_GAP_INITIAL_CONN_ITVL_MAX;
    cp.latency = BLE_GAP_INITIAL_CONN_LATENCY;
    cp.supervision_timeout = BLE_GAP_INITIAL_SUPERVISION_TIMEOUT;
    cp.min_ce_len = BLE_GAP_INITIAL_CONN_MIN_CE_LEN;
    cp.max_ce_len = BLE_GAP_INITIAL_CONN_MAX_CE_LEN;
    uint8_t own = s_own ? s_own : BLE_OWN_ADDR_PUBLIC;
    int rc = ble_gap_connect(own, &peer, BLE_HS_FOREVER, &cp, gap_event, NULL);
    s_last_conn_rc = rc;
    if (rc) {
        ESP_LOGW(TAG, "ble_gap_connect rc=%d (own=%u peer_type=%u)", rc, (unsigned)own, (unsigned)peer.type);
        link_clear(l);
        return nim_rc(rc);
    }
    return PEX_EPENDING;
}

int pex_bt_connect(const uint8_t *addr) {
    if (!addr) return PEX_EINVAL;
    if (!s_synced) return PEX_ESTATE;
    link_t *have = link_by_addr(addr);
    if (have && have->web && pex_self()) return PEX_EBUSY;
    if (have && !have->connecting) return PEX_OK;
    if (any_busy()) return PEX_EBUSY;
    uint8_t at = 0xff;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_nscan; i++) {
        if (addr_is(s_scan[i].addr, addr)) { at = s_scan[i].addr_type; break; }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (at == 0xff) return PEX_ENOENT;
    return connect_with_type(addr, at, 0);
}

int pex_bt_disconnect(const uint8_t *addr) {
    link_t *l = link_by_addr(addr);
    if (!l) return PEX_ENOENT;
    if (l->web && pex_self()) return PEX_EBUSY;
    if (l->connecting) {
        int rc = ble_gap_conn_cancel();
        if (rc == 0 || rc == BLE_HS_EALREADY) {
            link_clear(l);
            return PEX_OK;
        }
        return nim_rc(rc);
    }
    int rc = ble_gap_terminate(l->handle, BLE_ERR_REM_USER_CONN_TERM);
    return rc == 0 || rc == BLE_HS_EALREADY ? PEX_OK : nim_rc(rc);
}

int pex_bt_state(const uint8_t *addr, int *ready) {
    link_t *l = link_by_addr(addr);
    if (ready) *ready = l && l->ready;
    return l && !l->connecting ? PEX_BT_CONNECTED : PEX_BT_DISCONNECTED;
}
int pex_bt_mtu(const uint8_t *addr) {
    link_t *l = link_by_addr(addr);
    if (!l || l->connecting) return 0;
    return l->mtu ? l->mtu : (int)ble_att_mtu(l->handle);
}

int pex_bt_find(const uint8_t *addr, const char *svc, const char *chr, int instance) {
    link_t *l = link_by_addr(addr);
    if (!l || !l->ready) return PEX_ESTATE;
    if (!chr) return PEX_EINVAL;
    if (instance < 0) return PEX_EINVAL;
    char u[40];
    int seen = 0;
    for (int si = 0; si < l->nsvc; si++) {
        uuid_pex(&l->svc[si].uuid.u, u, sizeof u);
        if (svc && *svc && strcasecmp(u, svc) != 0) continue;
        for (int k = 0; k < l->svc[si].nchr; k++) {
            int ci = l->svc[si].first + k;
            uuid_pex(&l->chr[ci].uuid.u, u, sizeof u);
            if (strcasecmp(u, chr) != 0) continue;
            if (seen++ < instance) continue;
            return ci;
        }
    }
    return PEX_ENOENT;
}
int pex_bt_props(const uint8_t *addr, int chr) {
    link_t *l = link_by_addr(addr);
    if (!l || !l->ready || chr < 0 || chr >= l->nchr) return PEX_ENOENT;
    return l->chr[chr].props;
}

static int queue_op(const uint8_t *addr, int chr, int kind, const void *data, uint16_t len, int with_rsp, int want, int mode) {
    link_t *l = link_by_addr(addr);
    if (!l || l->connecting) return PEX_ESTATE;
    if (!l->ready) return PEX_ESTATE;
    if (chr < 0 || chr >= l->nchr) return PEX_ENOENT;
    if (l->web && pex_self()) return PEX_EBUSY;
    if (l->op.kind != OP_NONE || l->wait_sec) return PEX_EBUSY;
    memset(&l->op, 0, sizeof l->op);
    l->op.kind = kind;
    l->op.chr = chr;
    l->op.with_rsp = with_rsp;
    l->op.want_done = want;
    l->op.mode = (uint8_t)mode;
    l->op.len = len;
    if (data && len) memcpy(l->op.data, data, len);
    int rc = issue_op(l);
    if (rc) { clear_op(l); return nim_rc(rc); }
    if (kind == OP_WRITE && !with_rsp) {
        int w = want;
        int c = chr;
        uint8_t a[6];
        memcpy(a, l->addr, 6);
        clear_op(l);
        if (w) emit(a, PEX_BT_WRITE, c, NULL, 0, 0);
    }
    return PEX_OK;
}

int pex_bt_read(const uint8_t *addr, int chr) {
    if (chr < 0 || chr > 255) return PEX_EINVAL;
    return queue_op(addr, chr, OP_READ, NULL, 0, 0, 0, 0);
}
int pex_bt_write(const uint8_t *addr, int chr, const void *data, size_t len, int with_response, int want_done) {
    if (chr < 0 || chr > 255 || len > 0xffff) return PEX_EINVAL;
    if (len && !data) return PEX_EINVAL;
    if (len > QDATA) return PEX_EINVAL;
    int mtu = pex_bt_mtu(addr);
    if (mtu < 23) mtu = 23;
    if (len > (size_t)(mtu - 3)) return PEX_EINVAL;
    return queue_op(addr, chr, OP_WRITE, data, (uint16_t)len, with_response != 0, want_done != 0, 0);
}
int pex_bt_subscribe(const uint8_t *addr, int chr, int mode) {
    if (chr < 0 || chr > 255 || mode < 0 || mode > 2) return PEX_EINVAL;
    return queue_op(addr, chr, OP_SUB, NULL, 0, 1, 0, mode);
}

static bool require_periph_enabled(void) {
    if (!pex_self()) return true;
    if (!s_synced) {
        set_rej(PEX_GATT_REJ_NOT_READY, "BLE stack not ready yet");
        return false;
    }
    if (s_l2.hold || !policy_allows_layer3(pex_port_ms())) {
        char msg[96];
        snprintf(msg, sizeof msg, "BLE peripheral mode is disabled (policy: %s)",
                 ble_pex_disc_mode_name(s_disc_mode));
        set_rej(PEX_GATT_REJ_DISABLED, msg);
        return false;
    }
    return true;
}

int pex_gatt_begin(void) {
    if (!require_periph_enabled()) return PEX_ESTATE;
    void *own = cur_owner();
    if (s_stage.active && s_stage.owner != own) {
        set_rej(PEX_GATT_REJ_BUSY, "another module is currently building GATT services");
        return PEX_EBUSY;
    }
    memset(&s_stage, 0, sizeof s_stage);
    s_stage.active = true;
    s_stage.owner = own;
    s_gatt_have = 0;
    s_gatt_len = 0;
    set_rej(PEX_GATT_REJ_NONE, NULL);
    return PEX_OK;
}
int pex_gatt_set(const uint8_t *data, uint16_t len) {
    if (len && !data) { set_rej(PEX_GATT_REJ_INVALID, "NULL value buffer"); return PEX_EINVAL; }
    if (len > GATT_VAL) { set_rej(PEX_GATT_REJ_INVALID, "value exceeds 244 bytes"); return PEX_EINVAL; }
    if (len) memcpy(s_gatt_bytes, data, len);
    s_gatt_len = len;
    s_gatt_have = 1;
    return PEX_OK;
}
int pex_gatt_service(const char *uuid) {
    void *own = cur_owner();
    if (!s_stage.active || s_stage.owner != own) {
        set_rej(PEX_GATT_REJ_INVALID, "call pex_gatt_begin first");
        return PEX_EINVAL;
    }
    if (s_stage.nsvc >= SVC_MAX) {
        set_rej(PEX_GATT_REJ_FULL, "too many local GATT services");
        return PEX_ENOMEM;
    }
    ble_uuid_any_t u;
    if (parse_uuid(uuid, &u)) {
        set_rej(PEX_GATT_REJ_INVALID, "invalid service UUID");
        return PEX_EINVAL;
    }
    /* Reject reserved GAP (0x1800) and GATT (0x1801) services. */
    if (u.u.type == BLE_UUID_TYPE_16 && (u.u16.value == 0x1800 || u.u16.value == 0x1801)) {
        set_rej(PEX_GATT_REJ_SVC_EXISTS, "service UUID reserved by system");
        return PEX_EEXIST;
    }
    /* Reject active System MCUmgr SMP and NUS BLE-WS service UUIDs. */
#if CONFIG_BTGW_BLE_GATT_SMP
    if (s_smp_enabled) {
        ble_uuid_any_t su;
        if (parse_uuid(SMP_SVC, &su) == 0 && ble_uuid_cmp(&u.u, &su.u) == 0) {
            set_rej(PEX_GATT_REJ_SVC_EXISTS, "service UUID already registered by system MCUmgr SMP");
            return PEX_EEXIST;
        }
    }
#endif
    if (s_ws_enabled) {
        ble_uuid_any_t wu;
        if (parse_uuid(NUS_SVC, &wu) == 0 && ble_uuid_cmp(&u.u, &wu.u) == 0) {
            set_rej(PEX_GATT_REJ_SVC_EXISTS, "service UUID already registered by system BLE-WS (NUS)");
            return PEX_EEXIST;
        }
    }
    /* Reject service UUID already registered by another owner or earlier in this batch. */
    for (int i = 0; i < GATTS_SVCS; i++) {
        if (s_gsvcs[i].used && s_gsvcs[i].owner != own &&
            ble_uuid_cmp(&u.u, &s_gsvcs[i].uuid.u) == 0) {
            set_rej(PEX_GATT_REJ_SVC_EXISTS, "service UUID already registered by another owner");
            return PEX_EEXIST;
        }
    }
    for (int i = 0; i < s_stage.nsvc; i++) {
        if (ble_uuid_cmp(&u.u, &s_stage.svc[i].uuid.u) == 0) {
            set_rej(PEX_GATT_REJ_SVC_EXISTS, "duplicate service UUID in registration");
            return PEX_EEXIST;
        }
    }
    s_stage.svc[s_stage.nsvc].uuid = u;
    s_stage.svc[s_stage.nsvc].nchr = 0;
    s_stage.nsvc++;
    set_rej(PEX_GATT_REJ_NONE, NULL);
    return PEX_OK;
}
int pex_gatt_characteristic(const char *uuid, int properties) {
    void *own = cur_owner();
    if (!s_stage.active || s_stage.owner != own || s_stage.nsvc == 0) {
        set_rej(PEX_GATT_REJ_INVALID, "call pex_gatt_begin and pex_gatt_service first");
        return PEX_EINVAL;
    }
    if (properties < 0 || properties > 0xffff) {
        set_rej(PEX_GATT_REJ_INVALID, "invalid characteristic properties");
        return PEX_EINVAL;
    }
    int n = s_stage.svc[s_stage.nsvc - 1].nchr;
    if (n >= CHR_MAX) {
        set_rej(PEX_GATT_REJ_FULL, "too many characteristics in service");
        return PEX_ENOMEM;
    }
    ble_uuid_any_t u;
    if (parse_uuid(uuid, &u)) {
        set_rej(PEX_GATT_REJ_INVALID, "invalid characteristic UUID");
        return PEX_EINVAL;
    }
    /* Reject always-active GAP/GATT system characteristics. */
    if (uuid_is_reserved_chr(&u.u)) {
        set_rej(PEX_GATT_REJ_CHR_EXISTS, "characteristic UUID reserved by system");
        return PEX_EEXIST;
    }
    /* Reject active System MCUmgr SMP and NUS BLE-WS characteristic UUIDs. */
#if CONFIG_BTGW_BLE_GATT_SMP
    if (s_smp_enabled && uuid_matches_str(&u.u, SMP_CHR)) {
        set_rej(PEX_GATT_REJ_CHR_EXISTS, "characteristic UUID already registered by system MCUmgr SMP");
        return PEX_EEXIST;
    }
#endif
    if (s_ws_enabled && (uuid_matches_str(&u.u, NUS_RX) || uuid_matches_str(&u.u, NUS_TX))) {
        set_rej(PEX_GATT_REJ_CHR_EXISTS, "characteristic UUID already registered by system BLE-WS (NUS)");
        return PEX_EEXIST;
    }
    /* Reject characteristic UUID already registered by another active owner. */
    for (int i = 0; i < GATTS_CHRS; i++) {
        if (s_gchrs[i].used && s_gchrs[i].owner != own &&
            ble_uuid_cmp(&u.u, &s_gchrs[i].uuid.u) == 0) {
            set_rej(PEX_GATT_REJ_CHR_EXISTS, "characteristic UUID already registered by another owner");
            return PEX_EEXIST;
        }
    }
    /* Reject duplicate characteristic UUID anywhere in the staged registration. */
    for (int s = 0; s < s_stage.nsvc; s++) {
        for (int i = 0; i < s_stage.svc[s].nchr; i++) {
            if (ble_uuid_cmp(&u.u, &s_stage.svc[s].chr[i].uuid.u) == 0) {
                set_rej(PEX_GATT_REJ_CHR_EXISTS, "characteristic UUID already registered in service");
                return PEX_EEXIST;
            }
        }
    }
    stage_chr_t *sc = &s_stage.svc[s_stage.nsvc - 1].chr[n];
    memset(sc, 0, sizeof *sc);
    sc->uuid = u;
    sc->flags = (uint32_t)properties;
    sc->smp = 0;
    sc->vlen = 0;
    sc->voff = 0;
    if (s_gatt_have) {
        if (s_gatt_len) {
            if ((uint32_t)s_stage.blob_used + s_gatt_len > STAGE_BLOB_MAX) {
                set_rej(PEX_GATT_REJ_FULL, "GATT initial value staging buffer full");
                return PEX_ENOMEM;
            }
            sc->voff = s_stage.blob_used;
            memcpy(s_stage.blob + sc->voff, s_gatt_bytes, s_gatt_len);
            s_stage.blob_used = (uint16_t)(s_stage.blob_used + s_gatt_len);
            sc->vlen = s_gatt_len;
        }
        s_gatt_have = 0;
    }
    sc->id = s_next_chr_id++;
    s_stage.svc[s_stage.nsvc - 1].nchr = n + 1;
    set_rej(PEX_GATT_REJ_NONE, NULL);
    return sc->id;
}
int pex_gatt_commit(void) {
    if (!require_periph_enabled()) return PEX_ESTATE;
    int rc = gatts_commit_owner(cur_owner());
    if (rc == PEX_ESTATE) set_rej(PEX_GATT_REJ_NOT_READY, "BLE stack not ready yet");
    else if (rc == PEX_ENOMEM) set_rej(PEX_GATT_REJ_FULL, "GATT service/characteristic table full");
    else if (rc == PEX_EINVAL) set_rej(PEX_GATT_REJ_INVALID, "invalid or empty staged GATT service");
    else if (rc == PEX_OK) set_rej(PEX_GATT_REJ_NONE, NULL);
    return rc;
}

int pex_gatt_name(const char *name) {
    if (name && name[0]) {
        snprintf(s_custom_name, sizeof s_custom_name, "%.31s", name);
    } else {
        s_custom_name[0] = '\0';
    }
    if (s_synced) ble_svc_gap_device_name_set(active_gap_name());
    s_adv_dirty = true;
    adv_eval(true);
    return PEX_OK;
}

int pex_gatt_update(int chr, const void *data, uint16_t len) {
    if (len > GATT_VAL || (len && !data)) return PEX_EINVAL;
    void *own = cur_owner();
    int slot = gatts_find_chr_by_id(chr);
    if (slot < 0) return PEX_ENOENT;
    taskENTER_CRITICAL(&s_mux);
    if (!s_gchrs[slot].used || s_gchrs[slot].owner != own) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_ENOENT;
    }
    if (len) memcpy(s_gchrs[slot].val, data, len);
    s_gchrs[slot].vlen = len;
    taskEXIT_CRITICAL(&s_mux);
    return PEX_OK;
}

int pex_gatt_on_read(int chr, pex_gatt_read_fn fn, void *arg) {
    void *own = cur_owner();
    int slot = gatts_find_chr_by_id(chr);
    if (slot < 0) return PEX_ENOENT;
    taskENTER_CRITICAL(&s_mux);
    if (!s_gchrs[slot].used || s_gchrs[slot].owner != own) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_ENOENT;
    }
    s_gchrs[slot].read_fn = fn;
    s_gchrs[slot].read_arg = fn ? arg : NULL;
    taskEXIT_CRITICAL(&s_mux);
    return PEX_OK;
}

int pex_gatt_notify(const uint8_t *addr, int chr, const void *data, uint16_t len) {
    if (len > GATT_VAL || (len && !data)) return PEX_EINVAL;
    void *own = cur_owner();
    int slot = gatts_find_chr_by_id(chr);
    if (slot < 0) return PEX_ENOENT;
    uint16_t vh = 0, plen = 0;
    uint8_t payload[GATT_VAL];
    uint8_t subs_snap[NLINK];
    taskENTER_CRITICAL(&s_mux);
    if (!s_gchrs[slot].used || s_gchrs[slot].owner != own) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_ENOENT;
    }
    if (!(s_gchrs[slot].flags & 0x10u) || !s_gchrs[slot].val_handle) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_EINVAL;
    }
    if (data) {
        if (len) memcpy(s_gchrs[slot].val, data, len);
        s_gchrs[slot].vlen = len;
    }
    vh = s_gchrs[slot].val_handle;
    plen = s_gchrs[slot].vlen;
    if (plen) memcpy(payload, s_gchrs[slot].val, plen);
    memcpy(subs_snap, s_gchrs[slot].subs, sizeof subs_snap);
    taskEXIT_CRITICAL(&s_mux);

    if (addr) {
        link_t *l = connected(addr);
        if (!l) return PEX_ENOENT;
        int li = link_index(l);
        if (subs_snap[li] != 1) return 0;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(payload, plen);
        if (!om) return PEX_ENOMEM;
        int rc = ble_gatts_notify_custom(l->handle, vh, om);
        return rc == 0 ? 1 : (rc == BLE_HS_ENOMEM ? PEX_EAGAIN : nim_rc(rc));
    }

    int sent = 0, busy = 0;
    for (int i = 0; i < NLINK; i++) {
        if (!s_link[i].used || s_link[i].connecting || subs_snap[i] != 1) continue;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(payload, plen);
        if (!om) { busy++; continue; }
        int rc = ble_gatts_notify_custom(s_link[i].handle, vh, om);
        if (rc == 0) sent++;
        else if (rc == BLE_HS_ENOMEM) busy++;
    }
    if (sent == 0 && busy > 0) return PEX_EAGAIN;
    return sent;
}

int pex_gatt_indicate(const uint8_t *addr, int chr, const void *data, uint16_t len) {
    if (!addr || len > GATT_VAL || (len && !data)) return PEX_EINVAL;
    void *own = cur_owner();
    int slot = gatts_find_chr_by_id(chr);
    if (slot < 0) return PEX_ENOENT;
    link_t *l = connected(addr);
    if (!l) return PEX_ENOENT;
    int li = link_index(l);
    uint16_t vh = 0, plen = 0;
    uint8_t payload[GATT_VAL];
    taskENTER_CRITICAL(&s_mux);
    if (!s_gchrs[slot].used || s_gchrs[slot].owner != own) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_ENOENT;
    }
    if (!(s_gchrs[slot].flags & 0x20u) || !s_gchrs[slot].val_handle) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_EINVAL;
    }
    if (data) {
        if (len) memcpy(s_gchrs[slot].val, data, len);
        s_gchrs[slot].vlen = len;
    }
    if (s_gchrs[slot].subs[li] != 2) {
        taskEXIT_CRITICAL(&s_mux);
        return 0;
    }
    if (s_gchrs[slot].ind_busy[li]) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_EAGAIN;
    }
    s_gchrs[slot].ind_busy[li] = 1;
    vh = s_gchrs[slot].val_handle;
    plen = s_gchrs[slot].vlen;
    if (plen) memcpy(payload, s_gchrs[slot].val, plen);
    taskEXIT_CRITICAL(&s_mux);

    struct os_mbuf *om = ble_hs_mbuf_from_flat(payload, plen);
    if (!om) {
        taskENTER_CRITICAL(&s_mux);
        s_gchrs[slot].ind_busy[li] = 0;
        taskEXIT_CRITICAL(&s_mux);
        return PEX_ENOMEM;
    }
    int rc = ble_gatts_indicate_custom(l->handle, vh, om);
    if (rc != 0) {
        taskENTER_CRITICAL(&s_mux);
        s_gchrs[slot].ind_busy[li] = 0;
        taskEXIT_CRITICAL(&s_mux);
        return rc == BLE_HS_EBUSY ? PEX_EAGAIN : nim_rc(rc);
    }
    return 1;
}

int pex_gatt_subs(const uint8_t *addr, int chr) {
    void *own = cur_owner();
    int slot = gatts_find_chr_by_id(chr);
    if (slot < 0) return PEX_ENOENT;
    taskENTER_CRITICAL(&s_mux);
    if (!s_gchrs[slot].used || s_gchrs[slot].owner != own) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_ENOENT;
    }
    if (addr) {
        link_t *l = connected(addr);
        int res = l ? (int)s_gchrs[slot].subs[link_index(l)] : 0;
        taskEXIT_CRITICAL(&s_mux);
        return res;
    }
    int count = 0;
    for (int i = 0; i < NLINK; i++) if (s_gchrs[slot].subs[i]) count++;
    taskEXIT_CRITICAL(&s_mux);
    return count;
}

int pex_gatt_advertise_service(const char *uuid, int enable) {
    if (enable && !require_periph_enabled()) return PEX_ESTATE;
    if (!uuid || !uuid[0]) {
        set_rej(PEX_GATT_REJ_INVALID, "invalid service UUID");
        return PEX_EINVAL;
    }
    ble_uuid_any_t u;
    if (parse_uuid(uuid, &u) != 0) {
        set_rej(PEX_GATT_REJ_INVALID, "invalid service UUID");
        return PEX_EINVAL;
    }
    if (u.u.type != BLE_UUID_TYPE_16 && u.u.type != BLE_UUID_TYPE_128) {
        set_rej(PEX_GATT_REJ_INVALID, "service UUID must be 16-bit or 128-bit");
        return PEX_EINVAL;
    }
    bool is_128 = (u.u.type == BLE_UUID_TYPE_128);
    uint16_t u16 = is_128 ? 0 : u.u16.value;
    void *own = cur_owner();

    int existing = -1, free_i = -1;
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (!s_adv_svcs[i].used) { if (free_i < 0) free_i = i; continue; }
        if (s_adv_svcs[i].owner != own || s_adv_svcs[i].is_128 != is_128) continue;
        bool eq = is_128 ? (memcmp(s_adv_svcs[i].u128, u.u128.value, 16) == 0)
                         : (s_adv_svcs[i].u16 == u16);
        if (eq) { existing = i; break; }
    }
    if (!enable) {
        if (existing >= 0) {
            memset(&s_adv_svcs[existing], 0, sizeof s_adv_svcs[existing]);
            s_adv_dirty = true;
            adv_eval(true);
        }
        return PEX_OK;
    }
    if (existing >= 0) return PEX_OK;
    if (free_i < 0) return PEX_ENOMEM;
    s_adv_svcs[free_i].used = true;
    s_adv_svcs[free_i].owner = own;
    s_adv_svcs[free_i].is_128 = is_128;
    s_adv_svcs[free_i].u16 = u16;
    if (is_128) memcpy(s_adv_svcs[free_i].u128, u.u128.value, 16);
    s_rot_ms = pex_port_ms();
    s_adv_dirty = true;
    adv_eval(true);
    return PEX_OK;
}

int pex_gatt_reset(void) {
    void *own = cur_owner();
    gatts_remove_owner(own);
    adv_unload_owner(own);
    return PEX_OK;
}

int pex_adv_data(const uint8_t *adv, uint16_t adv_len, const uint8_t *scan_rsp, uint16_t scan_len) {
    if (adv_len > 31 || scan_len > 31) return PEX_EINVAL;
    if ((adv_len && !adv) || (scan_len && !scan_rsp)) return PEX_EINVAL;
    void *own = cur_owner();
    if (s_l2.owner && s_l2.owner != own && (s_l2.want || s_l2.adv_len)) return PEX_EBUSY;
    s_l2.owner = own;
    if (adv_len) memcpy(s_l2.adv, adv, adv_len);
    if (scan_len) memcpy(s_l2.rsp, scan_rsp, scan_len);
    s_l2.adv_len = (uint8_t)adv_len;
    s_l2.rsp_len = (uint8_t)scan_len;
    if (s_l2.flags == 0) s_l2.flags = PEX_ADV_CONNECTABLE | PEX_ADV_AUTO_RESTART;
    if (s_l2.want) {
        s_adv_dirty = true;
        return adv_eval(true);
    }
    return PEX_OK;
}

int pex_adv_config(uint32_t flags) {
    void *own = cur_owner();
    if (s_l2.owner && s_l2.owner != own && (s_l2.want || s_l2.adv_len)) return PEX_EBUSY;
    s_l2.owner = own;
    s_l2.flags = flags;
    if (s_l2.want) {
        s_adv_dirty = true;
        return adv_eval(true);
    }
    return PEX_OK;
}

int pex_adv_start(uint16_t interval_min, uint16_t interval_max) {
    uint16_t imin = interval_min ? interval_min : ADV_DEF_MIN;
    uint16_t imax = interval_max ? interval_max : ADV_DEF_MAX;
    if (imin < ADV_LO || imax > ADV_HI || imin > imax) return PEX_EINVAL;
    void *own = cur_owner();
    if (s_l2.owner && s_l2.owner != own && s_l2.want) return PEX_EBUSY;
    s_l2.owner = own;
    s_l2.imin = imin;
    s_l2.imax = imax;
    if (s_l2.flags == 0) s_l2.flags = PEX_ADV_CONNECTABLE | PEX_ADV_AUTO_RESTART;
    s_l2.hold = false;
    s_l2.want = true;
    s_adv_dirty = true;
    return adv_eval(true);
}

int pex_adv_stop(void) {
    void *own = cur_owner();
    if (s_l2.owner && s_l2.owner != own && s_l2.want) return PEX_EBUSY;
    s_l2.want = false;
    s_l2.hold = (own == GATTS_OWNER_HOST);
    if (s_l2.owner == own) s_l2.owner = NULL;
    s_adv_dirty = true;
    return adv_eval(true);
}

int pex_adv_set_interval(uint16_t min_ms, uint16_t max_ms) {
    void *own = cur_owner();
    if (min_ms == 0 && max_ms == 0) {
        if (s_int_ov.active && s_int_ov.owner == own) {
            s_int_ov.active = false;
            s_int_ov.owner = NULL;
            s_adv_dirty = true;
            adv_eval(true);
        }
        return PEX_OK;
    }
    if (max_ms == 0) max_ms = min_ms;
    if (min_ms < BLE_ADV_INT_MIN_MS || max_ms > BLE_ADV_INT_MAX_MS || min_ms > max_ms) {
        return PEX_EINVAL;
    }
    s_int_ov.owner = own;
    s_int_ov.active = true;
    s_int_ov.min_units = ms_to_adv_units(min_ms);
    s_int_ov.max_units = ms_to_adv_units(max_ms);
    s_adv_dirty = true;
    return adv_eval(true);
}

int pex_adv_beacon(const uint8_t *data, uint16_t len, uint32_t duration_ms, uint16_t interval_ms) {
    if (!data || len == 0 || len > 31) return PEX_EINVAL;
    if (duration_ms == 0 || duration_ms > 60000u) return PEX_EINVAL;
    uint16_t iv = interval_ms ? interval_ms : 100u;
    if (iv < BLE_ADV_INT_MIN_MS || iv > BLE_ADV_INT_MAX_MS) return PEX_EINVAL;
    memcpy(s_beacon.data, data, len);
    s_beacon.len = (uint8_t)len;
    s_beacon.interval_units = ms_to_adv_units(iv);
    s_beacon.end_ms = pex_port_ms() + duration_ms;
    s_beacon.active = true;
    s_adv_dirty = true;
    return adv_eval(true);
}

int pex_bt_role(const uint8_t *addr) {
    if (!addr) return PEX_BT_ROLE_NONE;
    link_t *l = connected(addr);
    if (!l) return PEX_BT_ROLE_NONE;
    return l->role ? (int)l->role : PEX_BT_ROLE_CENTRAL;
}

int pex_bt_periph_state(void) {
    return periph_state_flags();
}

int pex_gatt_last_error(char *buf, size_t cap) {
    if (buf && cap) snprintf(buf, cap, "%s", s_last_rej_msg);
    return s_last_rej;
}

int pex_bt_set_io(const char *io_capability, int mitm) {
    if (io_capability) {
        size_t i = 0;
        for (; i < sizeof IO_NAMES / sizeof IO_NAMES[0]; i++) {
            if (strcmp(IO_NAMES[i].name, io_capability) == 0) break;
        }
        if (i == sizeof IO_NAMES / sizeof IO_NAMES[0]) return PEX_EINVAL;
        s_io = IO_NAMES[i].cap;
    }
    if (mitm >= 0) s_mitm = mitm != 0;
    apply_sm();
    return PEX_OK;
}
int pex_bt_set_policy(const char *policy) {
    if (!policy) return PEX_EINVAL;
    if (strcmp(policy, "never") == 0) s_policy = POL_NEVER;
    else if (strcmp(policy, "on_demand") == 0) s_policy = POL_ON_DEMAND;
    else if (strcmp(policy, "always") == 0) s_policy = POL_ALWAYS;
    else return PEX_EINVAL;
    apply_sm();
    return PEX_OK;
}

static link_t *connected(const uint8_t *addr) {
    link_t *l = link_by_addr(addr);
    return l && !l->connecting ? l : NULL;
}

int pex_bt_passkey(const uint8_t *addr, uint32_t passkey) {
    if (!addr) return PEX_EINVAL;
    if (passkey > 999999) return PEX_EINVAL;
    if (s_policy == POL_NEVER) return PEX_ESTATE;
    link_t *l = connected(addr);
    if (!l) return PEX_ENOENT;
    if (l->io_action != BLE_SM_IOACT_INPUT && l->io_action != BLE_SM_IOACT_DISP) return PEX_EINVAL;
    uint8_t act = l->io_action;
    struct ble_sm_io io;
    memset(&io, 0, sizeof io);
    io.action = act;
    io.passkey = passkey;
    int rc = ble_sm_inject_io(l->handle, &io);
    if (rc == 0) {
        l->io_action = 0;
        if (act == BLE_SM_IOACT_DISP) {
            l->io_numcmp = passkey;
            l->io_disp_pin_valid = 1;
        } else if (pex_self()) {
            sec_push(addr, BLE_SEC_CB_ANSWERED, 0, "script");
        }
    }
    return rc == 0 ? PEX_OK : PEX_EINVAL;
}
int pex_bt_confirm(const uint8_t *addr, int accept) {
    if (!addr) return PEX_EINVAL;
    if (s_policy == POL_NEVER) return PEX_ESTATE;
    link_t *l = connected(addr);
    if (!l) return PEX_ENOENT;
    struct ble_sm_io io;
    memset(&io, 0, sizeof io);
    io.action = BLE_SM_IOACT_NUMCMP;
    io.numcmp_accept = accept ? 1 : 0;
    int rc = ble_sm_inject_io(l->handle, &io);
    if (rc == 0) {
        l->io_action = 0;
        if (pex_self()) sec_push(addr, BLE_SEC_CB_ANSWERED, 0, "script");
    }
    return rc == 0 ? PEX_OK : PEX_EIO;
}
int pex_bt_forget(const uint8_t *addr) {
    if (!s_synced) return PEX_ESTATE;
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int n = 0;
    s_store_pass = 1;
    int rc = ble_store_util_bonded_peers(peers, &n, CONFIG_BT_NIMBLE_MAX_BONDS);
    s_store_pass = 0;
    if (rc) return PEX_EIO;
    int found = 0;
    for (int i = 0; i < n; i++) {
        uint8_t disp[6];
        addr_from_le(disp, peers[i].val);
        if (addr && !addr_is(disp, addr)) continue;
        found = 1;
        s_store_pass = 1;
        int ur = ble_gap_unpair(&peers[i]);
        if (ur == BLE_HS_EBUSY) ble_store_util_delete_peer(&peers[i]);
        s_store_pass = 0;
    }
    if (addr && !found) return PEX_ENOENT;
    return PEX_OK;
}
static int peer_bonded(const uint8_t *disp) {
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int n = 0;
    s_store_pass = 1;
    int rc = ble_store_util_bonded_peers(peers, &n, CONFIG_BT_NIMBLE_MAX_BONDS);
    s_store_pass = 0;
    if (rc) return 0;
    for (int i = 0; i < n; i++) {
        uint8_t d[6];
        addr_from_le(d, peers[i].val);
        if (addr_is(d, disp)) return 1;
    }
    return 0;
}

int pex_bt_pair(const uint8_t *addr) {
    if (!addr) return PEX_EINVAL;
    if (s_policy == POL_NEVER) return PEX_ESTATE;
    link_t *l = connected(addr);
    if (!l) return PEX_ENOENT;
    l->had_bond = peer_bonded(addr);
    l->rekey = 0;
    int rc = ble_gap_security_initiate(l->handle);
    if (rc == 0 || rc == BLE_HS_EALREADY) return PEX_OK;
    return nim_rc(rc);
}

extern int r_esp_ble_ll_set_public_addr(const uint8_t *addr);
extern int ble_hs_id_set_pub(const uint8_t *pub_addr);

int pex_bt_set_addr(const uint8_t addr[6], int random) {
    if (!addr || (random != 0 && random != 1)) return PEX_EINVAL;
    if (!random) {
        uint8_t disp[6], le[6];
        bool all_zero = true;
        for (int i = 0; i < 6; i++) {
            if (addr[i] != 0) { all_zero = false; break; }
        }
        if (all_zero) {
            if (esp_read_mac(disp, ESP_MAC_BT) != ESP_OK) return PEX_EIO;
        } else {
            memcpy(disp, addr, 6);
        }
        addr_to_le(le, disp);
        if (s_synced && ble_gap_adv_active()) {
            (void)ble_gap_adv_stop();
        }
        if (r_esp_ble_ll_set_public_addr(le) != 0) return PEX_EIO;
        if (s_synced) {
            (void)ble_hs_id_set_pub(le);
        }
        s_rnd_valid = 0;
        s_own = BLE_OWN_ADDR_PUBLIC;
        s_adv_dirty = true;
        if (s_synced) {
            adv_eval(true);
        }
        return PEX_OK;
    }
    uint8_t disp[6], le[6];
    memcpy(disp, addr, 6);
    disp[0] = (uint8_t)((disp[0] & 0x3f) | 0xc0);
    addr_to_le(le, disp);
    int ones = popcount8(le[0]) + popcount8(le[1]) + popcount8(le[2]) +
               popcount8(le[3]) + popcount8(le[4]) + popcount8((uint8_t)(le[5] & 0x3f));
    if (ones == 0 || ones == 46) return PEX_EINVAL;
    memcpy(s_rnd_le, le, 6);
    s_rnd_valid = 1;
    if (!s_synced) return PEX_OK;
    int rc = ble_hs_id_set_rnd(le);
    if (rc) return PEX_EINVAL;
    s_own = BLE_OWN_ADDR_RANDOM;
    s_adv_dirty = true;
    adv_eval(true);
    return PEX_OK;
}

/* ---- The web front-end's view of links and GATT databases (ble_web.c).
 * Callers hold pex_host_lock, so pex_self() is NULL: these are host calls. */

int ble_link_view(const uint8_t *addr, ble_link_view_t *v) {
    link_t *l = link_by_addr(addr);
    if (!l || !v) return PEX_ENOENT;
    memset(v, 0, sizeof *v);
    v->up = !l->connecting;
    v->ready = l->ready;
    v->discovering = l->disc != DISC_IDLE;
    v->web = l->web;
    v->module = l->owner != NULL;
    v->mtu = l->connecting ? 0 : (l->mtu ? l->mtu : (int)ble_att_mtu(l->handle));
    v->role = l->role ? (int)l->role : PEX_BT_ROLE_CENTRAL;
    return PEX_OK;
}

int ble_link_max(void) { return NLINK; }

int ble_link_at(int i, uint8_t addr[6]) {
    if (i < 0 || i >= NLINK) return PEX_EINVAL;
    if (!s_link[i].used || s_link[i].connecting) return PEX_ENOENT;
    memcpy(addr, s_link[i].addr, 6);
    return PEX_OK;
}

int ble_web_connect(const uint8_t *addr) {
    link_t *have = link_by_addr(addr);
    if (have && have->owner) return PEX_EBUSY;
    if (have) {
        have->web = 1;          /* an incoming or orphaned link: the web takes it */
        return have->connecting ? PEX_EPENDING : PEX_OK;
    }
    int rc = pex_bt_connect(addr);
    link_t *l = link_by_addr(addr);
    if (l && (rc == PEX_EPENDING || rc == PEX_OK)) l->web = 1;
    return rc;
}

int ble_web_disconnect(const uint8_t *addr) {
    link_t *l = link_by_addr(addr);
    if (!l) return PEX_ENOENT;
    if (l->owner) return PEX_EBUSY;
    return pex_bt_disconnect(addr);
}

static size_t props_put(uint8_t p, char *dst, size_t cap) {
    static const struct { uint8_t bit; const char *name; } tbl[] = {
        { 0x01, "broadcast" }, { 0x02, "read" }, { 0x04, "write_no_response" },
        { 0x08, "write" }, { 0x10, "notify" }, { 0x20, "indicate" },
        { 0x40, "authenticated_signed_writes" }, { 0x80, "extended" },
    };
    size_t n = (size_t)snprintf(dst, cap, "[");
    int first = 1;
    for (size_t i = 0; i < sizeof tbl / sizeof tbl[0] && n < cap; i++) {
        if (!(p & tbl[i].bit)) continue;
        n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\"", first ? "" : ",", tbl[i].name);
        first = 0;
    }
    if (n < cap) n += (size_t)snprintf(dst + n, cap - n, "]");
    return n;
}

/* The RP2350's gattdb_summary_json shape. Descriptors: this database keeps
 * only each characteristic's CCCD, so that is all it lists. */
int ble_gatt_summary_json(const uint8_t *addr, char *dst, size_t cap) {
    link_t *l = link_by_addr(addr);
    if (!l || l->connecting) return PEX_ENOENT;
    int ndsc = 0;
    for (int i = 0; i < l->nchr; i++) ndsc += l->chr[i].cccd != 0;
    char u[40];
    size_t n = (size_t)snprintf(dst, cap,
        "{\"mtu\":%d,\"ready\":%s,\"truncated\":%s,\"counts\":"
        "{\"services\":%d,\"characteristics\":%d,\"descriptors\":%d},\"services\":[",
        l->mtu ? l->mtu : 23, l->ready ? "true" : "false", l->trunc ? "true" : "false",
        l->nsvc, l->nchr, ndsc);
    for (int si = 0; si < l->nsvc && n + 96 < cap; si++) {
        uuid_pex(&l->svc[si].uuid.u, u, sizeof u);
        n += (size_t)snprintf(dst + n, cap - n, "%s{\"id\":\"%d\",\"uuid\":\"%s\",\"characteristics\":%d}",
                              si ? "," : "", si, u, l->svc[si].nchr);
    }
    if (n + 3 < cap) n += (size_t)snprintf(dst + n, cap - n, "]}");
    return (int)n;
}

int ble_gatt_service_json(const uint8_t *addr, int si, char *dst, size_t cap) {
    link_t *l = link_by_addr(addr);
    if (!l || l->connecting || si < 0 || si >= l->nsvc) return PEX_ENOENT;
    const db_svc_t *s = &l->svc[si];
    char u[40], pj[120];
    uuid_pex(&s->uuid.u, u, sizeof u);
    size_t n = (size_t)snprintf(dst, cap, "{\"id\":\"%d\",\"uuid\":\"%s\",\"characteristics\":[", si, u);
    for (int k = 0; k < s->nchr && n + 200 < cap; k++) {
        const db_chr_t *c = &l->chr[s->first + k];
        uuid_pex(&c->uuid.u, u, sizeof u);
        props_put(c->props, pj, sizeof pj);
        n += (size_t)snprintf(dst + n, cap - n,
            "%s{\"id\":\"%d.%d\",\"uuid\":\"%s\",\"properties\":%u,\"flags\":%s,\"descriptors\":[",
            k ? "," : "", si, k, u, c->props, pj);
        if (c->cccd) n += (size_t)snprintf(dst + n, cap - n, "{\"id\":\"%d.%d.0\",\"uuid\":\"2902\"}", si, k);
        n += (size_t)snprintf(dst + n, cap - n, "]}");
    }
    if (n + 3 < cap) n += (size_t)snprintf(dst + n, cap - n, "]}");
    return (int)n;
}

/* "s.k" (service index, characteristic within it) to a link chr index. */
int ble_gatt_resolve(const uint8_t *addr, const char *path) {
    link_t *l = link_by_addr(addr);
    if (!l || !l->ready || !path) return PEX_ENOENT;
    char *end;
    long si = strtol(path, &end, 10);
    if (end == path || *end != '.' || si < 0 || si >= l->nsvc) return PEX_ENOENT;
    const char *p = end + 1;
    long k = strtol(p, &end, 10);
    if (end == p || *end || k < 0 || k >= l->svc[si].nchr) return PEX_ENOENT;
    return l->svc[si].first + (int)k;
}

/* The other way, for events: chr index to "s.k" and its UUID. */
int ble_gatt_where(const uint8_t *addr, int chr, int *si, int *k, char *uuid, size_t ucap) {
    link_t *l = link_by_addr(addr);
    if (!l || chr < 0 || chr >= l->nchr) return PEX_ENOENT;
    for (int s = 0; s < l->nsvc; s++) {
        if (chr >= l->svc[s].first && chr < l->svc[s].first + l->svc[s].nchr) {
            *si = s;
            *k = chr - l->svc[s].first;
            uuid_pex(&l->chr[chr].uuid.u, uuid, ucap);
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

/* bt.state: 1 once NimBLE has synced, with the identity address it uses. */
int ble_state(char *addr18) {
    addr18[0] = 0;
    if (!s_synced) return 0;
    uint8_t le[6], disp[6];
    uint8_t t = s_own == BLE_OWN_ADDR_RANDOM ? BLE_ADDR_RANDOM : BLE_ADDR_PUBLIC;
    if (ble_hs_id_copy_addr(t, le, NULL) == 0) {
        addr_from_le(disp, le);
        pex_bt_addr_str(disp, addr18);
    }
    return 1;
}

void ble_pex_set_disc_mode(ble_disc_mode_t mode) {
    s_disc_mode = mode;
    s_l2.hold = false;
    if (mode == BLE_DISC_RECENT_BOOT) {
        arm_boot_timer(pex_port_ms());
    } else if (mode == BLE_DISC_NEVER) {
        s_l2.want = false;
    }
    s_adv_dirty = true;
    adv_eval(true);
}

ble_disc_mode_t ble_pex_get_disc_mode(void) {
    return s_disc_mode;
}

void ble_pex_set_boot_timeout_s(uint32_t seconds) {
    if (seconds < BLE_BOOT_TIMEOUT_MIN_S) seconds = BLE_BOOT_TIMEOUT_MIN_S;
    if (seconds > BLE_BOOT_TIMEOUT_MAX_S) seconds = BLE_BOOT_TIMEOUT_MAX_S;
    s_boot_timeout_s = seconds;
    if (s_disc_mode == BLE_DISC_RECENT_BOOT) {
        arm_boot_timer(pex_port_ms());
        s_adv_dirty = true;
        adv_eval(true);
    }
}

uint32_t ble_pex_get_boot_timeout_s(void) {
    return s_boot_timeout_s;
}

uint32_t ble_pex_boot_remaining_s(void) {
    if (s_disc_mode != BLE_DISC_RECENT_BOOT) return 0;
    uint32_t now = pex_port_ms();
    if (!s_boot_armed) return s_boot_timeout_s;
    if (s_periph_links > 0) return s_boot_timeout_s;
    int32_t rem_ms = (int32_t)(s_boot_deadline_ms - now);
    if (rem_ms <= 0) return 0;
    return (uint32_t)((rem_ms + 999) / 1000);
}

void ble_pex_set_default_adv_interval_ms(uint16_t ms) {
    if (ms < BLE_ADV_INT_MIN_MS) ms = BLE_ADV_INT_MIN_MS;
    if (ms > BLE_ADV_INT_MAX_MS) ms = BLE_ADV_INT_MAX_MS;
    s_def_adv_int_ms = ms;
    s_adv_dirty = true;
    adv_eval(true);
}

uint16_t ble_pex_get_default_adv_interval_ms(void) {
    return s_def_adv_int_ms;
}

void ble_pex_set_discoverable(bool on) {
    ble_pex_set_disc_mode(on ? BLE_DISC_ALWAYS : BLE_DISC_NEVER);
}

bool ble_pex_is_discoverable(void) {
    return s_disc_mode != BLE_DISC_NEVER;
}

bool ble_pex_is_adv_active(void) {
    return s_synced && ble_gap_adv_active() != 0;
}

#if CONFIG_BTGW_BLE_GATT_SMP
bool ble_pex_set_smp(bool enable) {
    if (s_smp_enabled == enable && (!enable || s_smp_svc_live || !s_synced)) return true;
    int rc = gatts_apply_smp(enable);
    if (rc != PEX_OK) return false;
    s_smp_enabled = enable;
    s_adv_dirty = true;
    adv_eval(true);
    return true;
}

bool ble_pex_smp_enabled(void) {
    return s_smp_enabled;
}
#else
bool ble_pex_set_smp(bool enable) { (void)enable; return false; }
bool ble_pex_smp_enabled(void) { return false; }
#endif

bool ble_pex_set_ws(bool enable) {
    if (s_ws_enabled == enable && (!enable || s_ws_svc_live || !s_synced)) return true;
    int rc = gatts_apply_ws(enable);
    if (rc != PEX_OK) return false;
    s_ws_enabled = enable;
    s_adv_dirty = true;
    adv_eval(true);
    return true;
}

bool ble_pex_ws_enabled(void) {
    return s_ws_enabled;
}

uint16_t ble_pex_mtu_ceiling(void) {
    return BLE_MTU_CEILING;
}

uint16_t ble_pex_mtu_get(void) {
    return s_pref_mtu;
}

uint16_t ble_pex_mtu_saved(void) {
    return s_saved_mtu;
}

int ble_pex_mtu_set(uint16_t mtu) {
    if (mtu < BLE_MTU_MIN || mtu > BLE_MTU_CEILING) return PEX_EINVAL;
    s_pref_mtu = mtu;
    s_saved_mtu = mtu;
    bool req_active = false;
    taskENTER_CRITICAL(&s_mux);
    req_active = s_mtu_req.active;
    taskEXIT_CRITICAL(&s_mux);
    if (s_synced && !req_active) {
        ble_att_set_preferred_mtu(mtu);
    }
    return PEX_OK;
}

void ble_pex_mtu_restore(uint16_t pref, uint16_t saved) {
    s_pref_mtu = pref;
    s_saved_mtu = saved;
    bool req_active = false;
    taskENTER_CRITICAL(&s_mux);
    req_active = s_mtu_req.active;
    taskEXIT_CRITICAL(&s_mux);
    if (s_synced && !req_active) {
        ble_att_set_preferred_mtu(pref);
    }
}

static int on_live_mtu(uint16_t conn, const struct ble_gatt_error *err, uint16_t mtu, void *arg) {
    link_t *l = &s_link[(int)(intptr_t)arg];
    int match = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_mtu_req.active && s_mtu_req.stage == MTU_DIRECT && l->used && addr_is(l->addr, s_mtu_req.addr)) {
        match = 1;
    }
    taskEXIT_CRITICAL(&s_mux);
    if (!match) return 0;
    if (err->status == 0) {
        uint16_t got = mtu >= BLE_MTU_MIN ? mtu : ble_att_mtu(conn);
        if (got < BLE_MTU_MIN) got = BLE_MTU_MIN;
        l->mtu = got;
        mtu_req_finish_got(got);
        return 0;
    }
    /* Peer rejected or failed a second ATT Exchange MTU on the active link:
     * fall back to a clean disconnect + reconnect with the desired MTU. */
    taskENTER_CRITICAL(&s_mux);
    if (s_mtu_req.active && s_mtu_req.stage == MTU_DIRECT) {
        s_mtu_req.stage = MTU_WAIT_DISC;
        s_mtu_req.deadline_ms = pex_port_ms() + 20000u;
    }
    taskEXIT_CRITICAL(&s_mux);
    int trc = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    if (trc != 0 && trc != BLE_HS_EALREADY) {
        mtu_req_finish("failed", 0, false, "MTU exchange rejected by peer");
    }
    return 0;
}

int ble_pex_request_mtu(const uint8_t addr[6], uint16_t want_mtu, uint16_t *old_mtu_out) {
    if (!addr) return PEX_EINVAL;
    if (!s_synced) return PEX_ESTATE;
    link_t *l = connected(addr);
    if (!l) return PEX_ENOENT;
    if (want_mtu < BLE_MTU_MIN || want_mtu > BLE_MTU_CEILING) return PEX_EINVAL;
    uint16_t old_mtu = l->mtu ? l->mtu : ble_att_mtu(l->handle);
    if (old_mtu < BLE_MTU_MIN) old_mtu = BLE_MTU_MIN;
    if (old_mtu_out) *old_mtu_out = old_mtu;

    taskENTER_CRITICAL(&s_mux);
    if (s_mtu_req.active) {
        taskEXIT_CRITICAL(&s_mux);
        return PEX_EBUSY;
    }
    memset(&s_mtu_req, 0, sizeof s_mtu_req);
    s_mtu_req.active = true;
    s_mtu_req.stage = MTU_DIRECT;
    memcpy(s_mtu_req.addr, l->addr, 6);
    s_mtu_req.addr_type = l->addr_type;
    s_mtu_req.was_web = l->web;
    s_mtu_req.old_mtu = old_mtu;
    s_mtu_req.want_mtu = want_mtu;
    s_mtu_req.deadline_ms = pex_port_ms() + 10000u;
    taskEXIT_CRITICAL(&s_mux);

    ble_att_set_preferred_mtu(want_mtu);
    int rc = ble_gattc_exchange_mtu(l->handle, on_live_mtu, (void *)(intptr_t)link_index(l));
    if (rc == 0) return PEX_OK;
    if (rc == BLE_HS_EALREADY) {
        /* Already exchanged on this link: disconnect and reconnect cleanly so
         * the new preferred MTU is exchanged on a fresh ATT connection. */
        taskENTER_CRITICAL(&s_mux);
        s_mtu_req.stage = MTU_WAIT_DISC;
        s_mtu_req.deadline_ms = pex_port_ms() + 20000u;
        taskEXIT_CRITICAL(&s_mux);
        int trc = ble_gap_terminate(l->handle, BLE_ERR_REM_USER_CONN_TERM);
        if (trc == 0 || trc == BLE_HS_EALREADY) return PEX_OK;
        taskENTER_CRITICAL(&s_mux);
        s_mtu_req.active = false;
        s_mtu_req.stage = MTU_IDLE;
        taskEXIT_CRITICAL(&s_mux);
        ble_att_set_preferred_mtu(s_pref_mtu);
        return nim_rc(trc);
    }
    taskENTER_CRITICAL(&s_mux);
    s_mtu_req.active = false;
    s_mtu_req.stage = MTU_IDLE;
    taskEXIT_CRITICAL(&s_mux);
    ble_att_set_preferred_mtu(s_pref_mtu);
    return nim_rc(rc);
}

const char *ble_pex_policy_name(void) {
    if (s_policy == POL_NEVER) return "never";
    if (s_policy == POL_ALWAYS) return "always";
    return "on_demand";
}

const char *ble_pex_io_name(void) {
    for (size_t i = 0; i < sizeof IO_NAMES / sizeof IO_NAMES[0]; i++) {
        if (IO_NAMES[i].cap == s_io) return IO_NAMES[i].name;
    }
    return "keyboard_display";
}

bool ble_pex_mitm(void) {
    return s_mitm != 0;
}

int ble_pex_decline(const uint8_t addr[6]) {
    if (!addr) return PEX_EINVAL;
    link_t *l = connected(addr);
    if (!l) return PEX_ENOENT;
    if (l->io_action == BLE_SM_IOACT_NUMCMP) {
        struct ble_sm_io io;
        memset(&io, 0, sizeof io);
        io.action = BLE_SM_IOACT_NUMCMP;
        io.numcmp_accept = 0;
        int rc = ble_sm_inject_io(l->handle, &io);
        l->io_action = 0;
        return rc == 0 ? PEX_OK : PEX_EIO;
    }
    l->io_action = 0;
    int rc = ble_gap_terminate(l->handle, BLE_ERR_REM_USER_CONN_TERM);
    return rc == 0 || rc == BLE_HS_EALREADY ? PEX_OK : nim_rc(rc);
}

int ble_pex_bonds_json(char *dst, size_t cap) {
    if (!dst || cap < 3) return 0;
    if (!s_synced) return snprintf(dst, cap, "[]");
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int n = 0;
    s_store_pass = 1;
    int rc = ble_store_util_bonded_peers(peers, &n, CONFIG_BT_NIMBLE_MAX_BONDS);
    s_store_pass = 0;
    if (rc != 0 || n <= 0) return snprintf(dst, cap, "[]");
    size_t w = (size_t)snprintf(dst, cap, "[");
    int first = 1;
    for (int i = 0; i < n && w + 96 < cap; i++) {
        uint8_t disp[6];
        char a[18];
        addr_from_le(disp, peers[i].val);
        pex_bt_addr_str(disp, a);
        int k = snprintf(dst + w, cap - w,
                         "%s{\"index\":%d,\"addr\":\"%s\",\"addr_type\":%u,\"transport\":\"le\"}",
                         first ? "" : ",", i, a, (unsigned)peers[i].type);
        if (k < 0 || w + (size_t)k >= cap - 2) break;
        w += (size_t)k;
        first = 0;
    }
    w += (size_t)snprintf(dst + w, cap - w, "]");
    return (int)w;
}

void ble_pex_set_mtu_cb(ble_mtu_cb_t fn) { s_mtu_cb = fn; }
void ble_pex_set_sec_cb(ble_sec_cb_t fn) { s_sec_cb = fn; }
int ble_pex_last_conn_rc(void) { return s_last_conn_rc; }
int ble_pex_last_adv_rc(void) { return s_last_adv_rc; }

#if CONFIG_BTGW_BLE_GATT_SMP
size_t ble_pex_smp_take(uint8_t *dst, size_t cap, uint16_t *conn_out, uint16_t *handle_out) {
    if (!dst || !cap) return 0;
    size_t n = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_smp.ready) {
        n = s_smp.rx_want;
        if (n > cap) n = cap;
        memcpy(dst, s_smp.rx, n);
        if (conn_out) *conn_out = s_smp.conn;
        if (handle_out) *handle_out = s_smp.handle;
        s_smp.rx_len = 0;
        s_smp.rx_want = 0;
        s_smp.ready = 0;
    }
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

void ble_pex_smp_send_rsp(uint16_t conn, uint16_t handle, const uint8_t *rsp, size_t len) {
    if (!handle || !rsp || !len) return;
    uint16_t mtu = ble_att_mtu(conn);
    uint16_t chunk = (mtu > 3u) ? (uint16_t)(mtu - 3u) : 20u;
    for (size_t off = 0; off < len; ) {
        uint16_t n = (len - off > chunk) ? chunk : (uint16_t)(len - off);
        int rc = BLE_HS_ENOMEM;
        for (int tries = 0; tries < 40; tries++) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(rsp + off, n);
            if (!om) {
                vTaskDelay(pdMS_TO_TICKS(15));
                continue;
            }
            rc = ble_gatts_notify_custom(conn, handle, om);
            if (rc == 0) break;
            if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) break;
            vTaskDelay(pdMS_TO_TICKS(15));
        }
        if (rc != 0) {
            ESP_LOGW(TAG, "SMP notify failed rc=%d off=%u/%u", rc, (unsigned)off, (unsigned)len);
            break;
        }
        off += n;
    }
}
#else
size_t ble_pex_smp_take(uint8_t *dst, size_t cap, uint16_t *conn_out, uint16_t *handle_out) {
    (void)dst; (void)cap; (void)conn_out; (void)handle_out;
    return 0;
}
void ble_pex_smp_send_rsp(uint16_t conn, uint16_t handle, const uint8_t *rsp, size_t len) {
    (void)conn; (void)handle; (void)rsp; (void)len;
}
#endif

size_t ble_pex_ws_take(char *dst, size_t cap, uint16_t *conn_out) {
    if (!dst || cap < 2) return 0;
    size_t n = 0;
    taskENTER_CRITICAL(&s_mux);
    if (s_ws.ready_lines > 0 && s_ws.rx_len > 0) {
        char *nl = (char *)memchr(s_ws.rx, '\n', s_ws.rx_len);
        if (nl) {
            size_t line_len = (size_t)(nl - s_ws.rx);
            size_t consume = line_len + 1u;
            n = (line_len >= cap) ? (cap - 1u) : line_len;
            if (n) memcpy(dst, s_ws.rx, n);
            dst[n] = 0;
            if (conn_out) *conn_out = s_ws.conn;
            size_t rem = (size_t)s_ws.rx_len - consume;
            if (rem) memmove(s_ws.rx, s_ws.rx + consume, rem);
            s_ws.rx_len = (uint16_t)rem;
            s_ws.ready_lines--;
        } else {
            s_ws.ready_lines = 0;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

static void ws_notify_chunked(uint16_t conn, uint16_t vh, const char *line, size_t len) {
    if (!vh || !line || !len) return;
    uint16_t mtu = ble_att_mtu(conn);
    uint16_t chunk = (mtu > 3u) ? (uint16_t)(mtu - 3u) : 20u;
    /* Send line followed by '\n' framing terminator. Keep retries tightly bounded
     * (<= 20 ms per chunk) so a wedged/dead BLE central can never stall HTTP/WS
     * or other BLE clients. */
    size_t total = len + 1u;
    uint8_t tmp[256];
    if (chunk > sizeof tmp) chunk = sizeof tmp;
    int rc = 0;
    for (size_t off = 0; off < total; ) {
        uint16_t n = (total - off > chunk) ? chunk : (uint16_t)(total - off);
        for (uint16_t k = 0; k < n; k++) {
            size_t idx = off + k;
            tmp[k] = (idx < len) ? (uint8_t)line[idx] : (uint8_t)'\n';
        }
        rc = BLE_HS_ENOMEM;
        for (int tries = 0; tries < 4; tries++) {
            struct os_mbuf *om = ble_hs_mbuf_from_flat(tmp, n);
            if (!om) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            rc = ble_gatts_notify_custom(conn, vh, om);
            if (rc == 0 || (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY)) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (rc != 0) break;
        off += n;
    }
    uint32_t now = pex_port_ms();
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < NLINK; i++) {
        if (s_link[i].used && s_link[i].handle == conn) {
            if (rc == 0) {
                pipe_health_on_tx_ok(&s_ws_health[i], now);
            } else {
                (void)pipe_health_on_tx_stall_strike(&s_ws_health[i], now, PIPE_BLE_STALL_STRIKES);
            }
            break;
        }
    }
    taskEXIT_CRITICAL(&s_mux);
}

bool ble_pex_ws_has_subs(void) {
    if (!s_ws_svc_live || s_ws_tx_slot < 0) return false;
    bool any = false;
    uint32_t now = pex_port_ms();
    taskENTER_CRITICAL(&s_mux);
    if (s_ws_tx_slot >= 0 && s_gchrs[s_ws_tx_slot].used) {
        for (int i = 0; i < NLINK; i++) {
            if (s_link[i].used && s_link[i].role == PEX_BT_ROLE_PERIPHERAL && s_gchrs[s_ws_tx_slot].subs[i]) {
                (void)pipe_health_poll(&s_ws_health[i], now, PIPE_RX_IDLE_TIMEOUT_MS, 0u);
                if (pipe_health_is_active(&s_ws_health[i])) {
                    any = true;
                    break;
                }
            }
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return any;
}

int ble_pex_ws_list_subs(uint16_t *conns, int max) {
    if (!s_ws_svc_live || s_ws_tx_slot < 0 || !conns || max <= 0) return 0;
    int n = 0;
    uint32_t now = pex_port_ms();
    taskENTER_CRITICAL(&s_mux);
    if (s_ws_tx_slot >= 0 && s_gchrs[s_ws_tx_slot].used) {
        for (int i = 0; i < NLINK && n < max; i++) {
            if (s_link[i].used && s_link[i].role == PEX_BT_ROLE_PERIPHERAL && s_gchrs[s_ws_tx_slot].subs[i]) {
                (void)pipe_health_poll(&s_ws_health[i], now, PIPE_RX_IDLE_TIMEOUT_MS, 0u);
                if (pipe_health_is_active(&s_ws_health[i])) {
                    conns[n++] = s_link[i].handle;
                }
            }
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

void ble_pex_ws_send_line(uint16_t conn, const char *line, size_t len) {
    if (!s_ws_svc_live || s_ws_tx_slot < 0 || !line || !len) return;
    uint16_t vh = 0;
    bool sub = false;
    taskENTER_CRITICAL(&s_mux);
    if (s_ws_tx_slot >= 0 && s_gchrs[s_ws_tx_slot].used) {
        vh = s_gchrs[s_ws_tx_slot].val_handle;
        for (int i = 0; i < NLINK; i++) {
            if (s_link[i].used && s_link[i].handle == conn && s_gchrs[s_ws_tx_slot].subs[i]) {
                sub = true;
                break;
            }
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    if (sub && vh) ws_notify_chunked(conn, vh, line, len);
}

void ble_pex_ws_broadcast_line(const char *line, size_t len) {
    if (!s_ws_svc_live || s_ws_tx_slot < 0 || !line || !len) return;
    uint16_t vh = 0;
    uint16_t conns[NLINK];
    int ncon = 0;
    uint32_t now = pex_port_ms();
    taskENTER_CRITICAL(&s_mux);
    if (s_ws_tx_slot >= 0 && s_gchrs[s_ws_tx_slot].used) {
        vh = s_gchrs[s_ws_tx_slot].val_handle;
        for (int i = 0; i < NLINK; i++) {
            if (s_link[i].used && s_link[i].role == PEX_BT_ROLE_PERIPHERAL && s_gchrs[s_ws_tx_slot].subs[i]) {
                (void)pipe_health_poll(&s_ws_health[i], now, PIPE_RX_IDLE_TIMEOUT_MS, 0u);
                if (pipe_health_is_active(&s_ws_health[i])) {
                    conns[ncon++] = s_link[i].handle;
                }
            }
        }
    }
    taskEXIT_CRITICAL(&s_mux);
    for (int i = 0; i < ncon; i++) ws_notify_chunked(conns[i], vh, line, len);
}

#endif


