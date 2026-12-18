/*
 * Host unit tests for composable multi-owner BLE GATT Server (gattserver.c)
 * and Discovery Policy / 3-Layer Advertising Scheduler (peripheral.c).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <autoconf.h>
#include <btstack.h>
#include "bt/registry.h"
#include "bt/le/gattserver.h"
#include "bt/le/peripheral.h"

static int g_checks, g_failed;
#define CHECK(c, msg) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

/* ---- fake clock, launch gates, link count for BTGW_PERIPH_HOST_TEST ---- */
static uint32_t g_now_ms = 1000;
static bool g_wifi_up;
static bool g_wg_up;
static int g_link_count;

uint32_t periph_test_now_ms(void)     { return g_now_ms; }
bool     periph_test_wifi_up(void)    { return g_wifi_up; }
bool     periph_test_wg_up(void)      { return g_wg_up; }
int      periph_test_link_count(void) { return g_link_count; }

/* ---- fake BTstack ATT DB & ATT server ---- */
typedef struct {
    uint16_t handle;
    uint16_t uuid16;
    uint8_t  uuid128[16];
    bool     is_128;
    uint16_t props;
    bool     is_svc;
    bool     is_cccd;
} fake_attr_t;

static fake_attr_t g_db[128];
static int g_db_n;
static uint16_t g_next_handle;
static uint8_t g_db_dummy[64];
static att_read_callback_t g_att_read_cb;
static att_write_callback_t g_att_write_cb;
static btstack_packet_handler_t g_att_pkt_cb;
static int g_can_send = 1;
static int g_notify_count;
static uint16_t g_last_notify_con, g_last_notify_handle, g_last_notify_len;
static uint8_t g_last_notify_val[256];
static int g_ind_count;
static uint16_t g_last_ind_con, g_last_ind_handle, g_last_ind_len;
static uint8_t g_last_ind_val[256];
static btstack_context_callback_registration_t *g_csn_cb;

void att_db_util_init(void) {
    memset(g_db, 0, sizeof g_db);
    g_db_n = 0;
    g_next_handle = 1;
}
uint16_t att_db_util_add_service_uuid16(uint16_t uuid16) {
    uint16_t h = g_next_handle++;
    if (g_db_n < 128) {
        g_db[g_db_n++] = (fake_attr_t){ .handle = h, .uuid16 = uuid16, .is_svc = true };
    }
    return h;
}
uint16_t att_db_util_add_service_uuid128(const uint8_t *uuid128) {
    uint16_t h = g_next_handle++;
    if (g_db_n < 128) {
        fake_attr_t *a = &g_db[g_db_n++];
        a->handle = h;
        a->is_128 = true;
        a->is_svc = true;
        memcpy(a->uuid128, uuid128, 16);
    }
    return h;
}
static uint16_t add_chr_common(uint16_t uuid16, const uint8_t *uuid128, bool is_128, uint16_t props) {
    g_next_handle++; /* characteristic declaration handle */
    uint16_t vh = g_next_handle++;
    if (g_db_n < 128) {
        fake_attr_t *a = &g_db[g_db_n++];
        a->handle = vh;
        a->uuid16 = uuid16;
        a->is_128 = is_128;
        a->props = props;
        if (is_128) { memcpy(a->uuid128, uuid128, 16); }
    }
    if (props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE)) {
        uint16_t ch = g_next_handle++;
        if (g_db_n < 128) {
            g_db[g_db_n++] = (fake_attr_t){ .handle = ch, .uuid16 = 0x2902, .is_cccd = true };
        }
    }
    return vh;
}
uint16_t att_db_util_add_characteristic_uuid16(uint16_t uuid16, uint16_t props,
                                               uint8_t rp, uint8_t wp, uint8_t *d, uint16_t dl) {
    (void)rp; (void)wp; (void)d; (void)dl;
    return add_chr_common(uuid16, NULL, false, props);
}
uint16_t att_db_util_add_characteristic_uuid128(const uint8_t *uuid128, uint16_t props,
                                                uint8_t rp, uint8_t wp, uint8_t *d, uint16_t dl) {
    (void)rp; (void)wp; (void)d; (void)dl;
    return add_chr_common(0, uuid128, true, props);
}
uint8_t *att_db_util_get_address(void) { return g_db_dummy; }
uint16_t att_db_util_get_size(void) { return (uint16_t)(g_db_n * 24u); }

static uint16_t find_handle_u16(uint16_t u16) {
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && !g_db[i].is_128 && g_db[i].uuid16 == u16) {
            return g_db[i].handle;
        }
    }
    return 0;
}
static int count_services(void) {
    int n = 0;
    for (int i = 0; i < g_db_n; i++) { if (g_db[i].is_svc) { n++; } }
    return n;
}

void att_server_init(const uint8_t *db, att_read_callback_t rcb, att_write_callback_t wcb) {
    (void)db;
    g_att_read_cb = rcb;
    g_att_write_cb = wcb;
}
void att_server_register_packet_handler(btstack_packet_handler_t h) { g_att_pkt_cb = h; }
int  att_server_can_send_packet_now(hci_con_handle_t con) { (void)con; return g_can_send; }
uint16_t att_server_get_mtu(hci_con_handle_t con) { (void)con; return 256; }
uint8_t att_server_notify(hci_con_handle_t con, uint16_t h, const uint8_t *v, uint16_t len) {
    g_notify_count++;
    g_last_notify_con = con;
    g_last_notify_handle = h;
    g_last_notify_len = len;
    if (len && len <= sizeof g_last_notify_val) { memcpy(g_last_notify_val, v, len); }
    return 0;
}
uint8_t att_server_indicate(hci_con_handle_t con, uint16_t h, const uint8_t *v, uint16_t len) {
    g_ind_count++;
    g_last_ind_con = con;
    g_last_ind_handle = h;
    g_last_ind_len = len;
    if (len && len <= sizeof g_last_ind_val) { memcpy(g_last_ind_val, v, len); }
    return 0;
}
uint8_t att_server_register_can_send_now_callback(btstack_context_callback_registration_t *cb, hci_con_handle_t con) {
    (void)con;
    g_csn_cb = cb;
    return 0;
}
uint8_t att_server_request_to_send_notification(btstack_context_callback_registration_t *cb, hci_con_handle_t con) {
    return att_server_register_can_send_now_callback(cb, con);
}
uint16_t att_read_callback_handle_blob(const uint8_t *blob, uint16_t blob_size,
                                       uint16_t offset, uint8_t *buf, uint16_t buf_size) {
    if (!buf) { return blob_size; }
    if (offset >= blob_size) { return 0; }
    uint16_t rem = (uint16_t)(blob_size - offset);
    if (rem > buf_size) { rem = buf_size; }
    memcpy(buf, blob + offset, rem);
    return rem;
}

/* ---- fake BTstack GAP/HCI ---- */
static btstack_packet_callback_registration_t *g_hci_cb;
static int g_adv_on;
static bool g_peer_bonded[4];
static uint8_t g_peer_key_sz[4];
static int peer_slot(hci_con_handle_t con) {
    if (con == 0x0040) { return 0; }
    if (con == 0x0041) { return 1; }
    return 2;
}
bool gap_bonded(hci_con_handle_t con) { return g_peer_bonded[peer_slot(con)]; }
uint8_t gap_encryption_key_size(hci_con_handle_t con) { return g_peer_key_sz[peer_slot(con)]; }
static uint8_t g_adv_type;
static uint16_t g_adv_imin, g_adv_imax;
static uint8_t g_adv_data[31], g_scan_data[31];
static uint8_t g_adv_len, g_scan_len;

void hci_add_event_handler(btstack_packet_callback_registration_t *cb) { g_hci_cb = cb; }
void gap_advertisements_set_params(uint16_t imin, uint16_t imax, uint8_t type,
                                   uint8_t own, bd_addr_t dir, uint8_t ch, uint8_t fp) {
    (void)own; (void)dir; (void)ch; (void)fp;
    g_adv_imin = imin; g_adv_imax = imax; g_adv_type = type;
}
void gap_advertisements_set_data(uint8_t len, uint8_t *data) {
    g_adv_len = len;
    if (len) { memcpy(g_adv_data, data, len); }
}
void gap_scan_response_set_data(uint8_t len, uint8_t *data) {
    g_scan_len = len;
    if (len) { memcpy(g_scan_data, data, len); }
}
void gap_advertisements_enable(int en) { g_adv_on = en ? 1 : 0; }
void gap_random_address_set(const bd_addr_t a) { (void)a; }

static void emit_hci_working(void) {
    uint8_t pkt[3] = { BTSTACK_EVENT_STATE, 1, HCI_STATE_WORKING };
    if (g_hci_cb) { g_hci_cb->callback(HCI_EVENT_PACKET, 0, pkt, sizeof pkt); }
}

/* ---- fake registry & SMP & API ---- */
static bt_device_t g_devs[4];
bt_device_t *bt_registry_find(const uint8_t *addr, bt_transport_t t) {
    (void)t;
    for (int i = 0; i < 4; i++) {
        if (g_devs[i].connected && memcmp(g_devs[i].addr, addr, 6) == 0) { return &g_devs[i]; }
    }
    return NULL;
}
bt_device_t *bt_registry_by_handle(uint16_t h) {
    for (int i = 0; i < 4; i++) {
        if (g_devs[i].connected && g_devs[i].con_handle == h) { return &g_devs[i]; }
    }
    return NULL;
}
size_t smp_process(const uint8_t *req, size_t req_len, uint8_t *rsp, size_t rsp_cap) {
    if (req_len > rsp_cap) { return 0; }
    memcpy(rsp, req, req_len);
    return req_len;
}
void api_reply_ok(api_reply_fn r, void *c, long id, const char *j) { (void)r; (void)c; (void)id; (void)j; }
void api_reply_err(api_reply_fn r, void *c, long id, const char *co, const char *m) { (void)r; (void)c; (void)id; (void)co; (void)m; }
bool api_json_str(const char *j, const char *k, char *o, size_t c) { (void)j; (void)k; (void)o; (void)c; return false; }

/* ---- event capture & read trampoline ---- */
typedef struct {
    uint8_t kind;
    uint8_t addr[6];
    int16_t chr;
    int16_t status;
    uint16_t len;
    uint8_t data[64];
} cap_ev_t;
static cap_ev_t g_evs[32];
static int g_ev_n;

static void on_gatts_event(int kind, const uint8_t *addr, int chr,
                           const uint8_t *data, uint16_t len, int status) {
    if (g_ev_n < 32) {
        cap_ev_t *e = &g_evs[g_ev_n++];
        memset(e, 0, sizeof *e);
        e->kind = (uint8_t)kind;
        if (addr) { memcpy(e->addr, addr, 6); }
        e->chr = (int16_t)chr;
        e->status = (int16_t)status;
        e->len = len > sizeof e->data ? (uint16_t)sizeof e->data : len;
        if (data && e->len) { memcpy(e->data, data, e->len); }
    }
}

typedef int (*test_read_fn)(void *arg, const uint8_t *addr, int chr,
                            uint16_t offset, uint8_t *out, uint16_t max_len);
static int read_tramp(void *owner, void *fn, void *arg,
                      const uint8_t *addr, int chr,
                      uint16_t offset, uint8_t *out, uint16_t max_len) {
    (void)owner;
    return ((test_read_fn)fn)(arg, addr, chr, offset, out, max_len);
}

static int g_cb_read_calls;
static int dyn_read_cb(void *arg, const uint8_t *addr, int chr,
                       uint16_t offset, uint8_t *out, uint16_t max_len) {
    (void)addr; (void)chr; (void)offset;
    g_cb_read_calls++;
    const char *msg = (const char *)arg;
    size_t n = strlen(msg);
    if (n > max_len) { n = max_len; }
    memcpy(out, msg, n);
    return (int)n;
}

static bool scan_has_u128_prefix(const uint8_t *buf, uint8_t len, uint8_t b0, uint8_t b15) {
    uint8_t i = 0;
    while (i + 1 < len) {
        uint8_t fl = buf[i];
        if (fl == 0 || i + 1 + fl > len) { break; }
        uint8_t adt = buf[i + 1];
        if ((adt == 0x06 || adt == 0x07) && fl == 17) {
            if (buf[i + 2] == b0 && buf[i + 2 + 15] == b15) { return true; }
        }
        i = (uint8_t)(i + 1 + fl);
    }
    return false;
}

static void test_gatt_composable_and_rw(void) {
    void *modA = (void *)(uintptr_t)0xA001;
    void *modB = (void *)(uintptr_t)0xB002;
    const uint8_t peer1[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01 };
    const uint8_t peer2[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x02 };

    memset(g_devs, 0, sizeof g_devs);
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0040, .role = 1 };
    memcpy(g_devs[0].addr, peer1, 6);
    g_devs[1] = (bt_device_t){ .connected = true, .con_handle = 0x0041, .role = 1 };
    memcpy(g_devs[1].addr, peer2, 6);

    gatt_server_init("btgw-unit");
    gatt_server_set_hooks(read_tramp, on_gatts_event);
    CHECK(count_services() == 2, "base DB has GAP (0x1800) + GATT (0x1801)");

    /* Subscribe peer1 to GATT Service Changed (0x2A05) CCCD */
    uint16_t sc_h = find_handle_u16(0x2A05);
    CHECK(sc_h != 0, "Service Changed 0x2A05 present");
    uint8_t cccd_ind[2] = { 0x02, 0x00 };
    CHECK(g_att_write_cb(0x0040, (uint16_t)(sc_h + 1), 0, 0, cccd_ind, 2) == 0, "subscribe 0x2A05 ok");

    /* Enable System MCUmgr SMP service */
    g_ind_count = 0;
    const char *err = NULL;
    CHECK(gatt_server_set_smp(true, &err), "enable System SMP ok");
    CHECK(gatt_server_smp_enabled(), "SMP enabled");
    CHECK(count_services() == 3, "GAP + GATT + System SMP");
    CHECK(g_ind_count == 1 && g_last_ind_handle == sc_h, "Service Changed indication sent on SMP enable");

    /* Mod A registers service 0xAAA0 with 2 chars: cached read/write + notify/indicate */
    CHECK(gatt_server_begin_owner(modA, &err), "modA begin");
    CHECK(gatt_server_add_service_owner(modA, "aaa0", &err), "modA svc");
    const uint8_t init_v[] = { 0x11, 0x22, 0x33 };
    int a_rw = gatt_server_add_chr_owner(modA, "aaa1", 0x02 | 0x08 | 0x10 | 0x20, init_v, sizeof init_v, NULL, &err);
    int a_cb = gatt_server_add_chr_owner(modA, "aaa2", 0x02, NULL, 0, NULL, &err);
    CHECK(a_rw >= 0 && a_cb >= 0 && a_rw != a_cb, "modA stable chr_ids");
    CHECK(gatt_server_commit_owner(modA, &err), "modA commit");
    CHECK(count_services() == 4, "GAP + GATT + SMP + modA");

    /* Mod B registers service 0xBBB0 without clobbering Mod A or System SMP */
    CHECK(gatt_server_begin_owner(modB, &err), "modB begin");
    CHECK(gatt_server_add_service_owner(modB, "bbb0", &err), "modB svc");
    const uint8_t b_init[] = { 0x99 };
    int b_c = gatt_server_add_chr_owner(modB, "bbb1", 0x02 | 0x08, b_init, sizeof b_init, NULL, &err);
    CHECK(b_c >= 0 && b_c != a_rw && b_c != a_cb, "modB chr_id distinct");
    CHECK(gatt_server_commit_owner(modB, &err), "modB commit");
    CHECK(count_services() == 5, "GAP + GATT + SMP + modA + modB all coexist");

    /* Mode 1: Cached read + live update */
    uint16_t h_a_rw = find_handle_u16(0xAAA1);
    CHECK(h_a_rw != 0, "modA aaa1 handle found");
    uint8_t rbuf[32];
    CHECK(g_att_read_cb(0x0040, h_a_rw, 0, NULL, 0) == 3, "cached length probe == 3");
    CHECK(g_att_read_cb(0x0040, h_a_rw, 0, rbuf, sizeof rbuf) == 3 && rbuf[0] == 0x11 && rbuf[2] == 0x33, "cached value matches");

    const uint8_t upd[] = { 0x42, 0x43 };
    CHECK(gatt_server_update(modB, a_rw, upd, sizeof upd) < 0, "modB cannot update modA char");
    CHECK(gatt_server_update(modA, a_rw, upd, sizeof upd) == 0, "modA updates own char");
    CHECK(g_att_read_cb(0x0040, h_a_rw, 0, rbuf, sizeof rbuf) == 2 && rbuf[0] == 0x42, "updated cached value served");

    /* Mode 2: On-demand read callback (2-call BTstack probe+copy invokes cb ONCE) */
    uint16_t h_a_cb = find_handle_u16(0xAAA2);
    CHECK(gatt_server_on_read(modA, a_cb, (void *)dyn_read_cb, (void *)"live-dyn") == 0, "register read cb");
    g_cb_read_calls = 0;
    uint16_t plen = g_att_read_cb(0x0040, h_a_cb, 0, NULL, 0);
    CHECK(plen == 8 && g_cb_read_calls == 1, "length probe invokes callback once");
    uint16_t clen = g_att_read_cb(0x0040, h_a_cb, 0, rbuf, sizeof rbuf);
    CHECK(clen == 8 && memcmp(rbuf, "live-dyn", 8) == 0 && g_cb_read_calls == 1, "copy phase serves cached callback output without second call");

    /* Local write updates cached value and emits PEX_BT_LOCAL_WRITE (26) */
    g_ev_n = 0;
    uint8_t wval[] = { 0xDE, 0xAD, 0xBE, 0xEF };
    CHECK(g_att_write_cb(0x0040, h_a_rw, 0, 0, wval, sizeof wval) == 0, "local write ok");
    CHECK(g_ev_n == 1 && g_evs[0].kind == 26 && g_evs[0].chr == a_rw && g_evs[0].len == 4, "PEX_BT_LOCAL_WRITE emitted");

    /* CCCD subscriptions, notify, indicate, PEX_EAGAIN, IND_DONE */
    g_ev_n = 0;
    uint8_t cccd_ntf[2] = { 0x01, 0x00 };
    CHECK(g_att_write_cb(0x0040, (uint16_t)(h_a_rw + 1), 0, 0, cccd_ntf, 2) == 0, "peer1 sub notify");
    CHECK(g_ev_n == 1 && g_evs[0].kind == 27 && g_evs[0].chr == a_rw && g_evs[0].status == 1, "PEX_BT_LOCAL_SUB(1) emitted");
    CHECK(gatt_server_subs(modA, peer1, a_rw) == 1 && gatt_server_subs(modA, NULL, a_rw) == 1, "subs reports peer1=1, total=1");

    g_notify_count = 0;
    const uint8_t nval[] = { 0x77, 0x88 };
    CHECK(gatt_server_notify(modA, NULL, a_rw, nval, sizeof nval) == 1, "broadcast notify sent to 1 subscribed peer");
    CHECK(g_notify_count == 1 && g_last_notify_con == 0x0040 && g_last_notify_len == 2, "att_server_notify called");

    /* Peer2 subscribes for indicate; test PEX_EAGAIN when can_send=0 then success + IND_DONE */
    CHECK(g_att_write_cb(0x0041, (uint16_t)(h_a_rw + 1), 0, 0, cccd_ind, 2) == 0, "peer2 sub indicate");
    CHECK(gatt_server_subs(modA, peer2, a_rw) == 2 && gatt_server_subs(modA, NULL, a_rw) == 2, "subs reports peer2=2, total=2");
    g_can_send = 0;
    CHECK(gatt_server_indicate(modA, peer2, a_rw, nval, sizeof nval) == -11, "indicate returns EAGAIN when controller busy");
    g_can_send = 1;
    g_ind_count = 0;
    CHECK(gatt_server_indicate(modA, peer2, a_rw, nval, sizeof nval) == 1, "indicate sent when ready");
    CHECK(g_ind_count == 1 && g_last_ind_con == 0x0041, "att_server_indicate called");

    /* Simulate ATT_EVENT_HANDLE_VALUE_INDICATION_COMPLETE -> PEX_BT_LOCAL_IND_DONE (28) */
    g_ev_n = 0;
    uint8_t ind_pkt[7] = { ATT_EVENT_HANDLE_VALUE_INDICATION_COMPLETE, 5, 0, 0x41, 0x00, (uint8_t)(h_a_rw & 0xff), (uint8_t)(h_a_rw >> 8) };
    g_att_pkt_cb(HCI_EVENT_PACKET, 0, ind_pkt, sizeof ind_pkt);
    CHECK(g_ev_n == 1 && g_evs[0].kind == 28 && g_evs[0].chr == a_rw && g_evs[0].status == 0, "PEX_BT_LOCAL_IND_DONE emitted");

    /* Disconnect peer1 clears its CCCD and emits PEX_BT_LOCAL_SUB(0) */
    g_ev_n = 0;
    gatt_server_on_disconnect(0x0040, peer1);
    CHECK(gatt_server_subs(modA, peer1, a_rw) == 0 && gatt_server_subs(modA, NULL, a_rw) == 1, "peer1 CCCD cleared on disconnect");
    CHECK(g_ev_n == 1 && g_evs[0].kind == 27 && g_evs[0].status == 0, "disconnect emits LOCAL_SUB(0)");

    /* Rejection tests: reserved GAP/GATT, active System SMP, duplicate service by other owner,
     * duplicate service in batch, and duplicate characteristic in service. */
    const char *rej_msg = NULL;
    CHECK(gatt_server_begin_owner(modB, &err), "modB begin for rejection checks");
    CHECK(!gatt_server_add_service_owner(modB, "1800", &err), "GAP 1800 rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS && rej_msg && *rej_msg, "GAP rejection reason is SVC_EXISTS");
    CHECK(!gatt_server_add_service_owner(modB, "1801", &err), "GATT 1801 rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "GATT rejection reason is SVC_EXISTS");
    CHECK(!gatt_server_add_service_owner(modB, "8d53dc1d-1db7-4cd3-868b-8a527460aa84", &err), "active System SMP UUID rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "SMP rejection reason is SVC_EXISTS");
    CHECK(!gatt_server_add_service_owner(modB, "aaa0", &err), "modA's active service UUID rejected for modB");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "cross-owner dup service reason is SVC_EXISTS");
    CHECK(gatt_server_add_service_owner(modB, "bbb0", &err), "modB can re-register its own service UUID");
    CHECK(!gatt_server_add_service_owner(modB, "bbb0", &err), "duplicate service in same batch rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "same-batch dup service reason is SVC_EXISTS");
    CHECK(gatt_server_add_chr_owner(modB, "bbb1", 0x02, b_init, sizeof b_init, NULL, &err) >= 0, "modB bbb1 ok");
    CHECK(gatt_server_add_chr_owner(modB, "bbb1", 0x02, b_init, sizeof b_init, NULL, &err) == -17, "duplicate char in service rejected with EEXIST");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_CHR_EXISTS, "dup char reason is CHR_EXISTS");
    CHECK(gatt_server_commit_owner(modB, &err), "modB re-commit succeeds");

    /* Per-characteristic active bond enforcement (GATTS_PERM_READ_BOND / WRITE_BOND)
     * and global bond.policy == "always" (gatt_server_set_require_bond). */
    const uint8_t sec_init[] = "secret";
    CHECK(gatt_server_begin_owner(modB, &err), "modB begin for bond checks");
    CHECK(gatt_server_add_service_owner(modB, "bbb0", &err), "modB service bbb0");
    int b_open = gatt_server_add_chr_owner(modB, "bbb1", 0x02 | 0x08, b_init, sizeof b_init, NULL, &err);
    int b_bond = gatt_server_add_chr_owner(modB, "bbb2",
                                           0x02 | 0x08 | GATTS_PERM_READ_BOND | GATTS_PERM_WRITE_BOND,
                                           sec_init, sizeof sec_init - 1, NULL, &err);
    CHECK(b_open >= 0 && b_bond >= 0, "modB open + bond-required chars added");
    CHECK(gatt_server_commit_owner(modB, &err), "modB bond test commit");
    uint16_t h_open = find_handle_u16(0xBBB1);
    uint16_t h_bond = find_handle_u16(0xBBB2);
    CHECK(h_open != 0 && h_bond != 0, "open and bond handles exist");

    /* Default global policy (require_bond=false): open char succeeds unbonded;
     * bond-required char fails with ATT_ERROR_INSUFFICIENT_AUTHENTICATION (0x05). */
    gatt_server_set_require_bond(false);
    g_peer_bonded[0] = false; g_peer_key_sz[0] = 0;
    uint8_t wr_try[] = { 0x42 };
    CHECK(g_att_read_cb(0x0040, h_open, 0, NULL, 0) == sizeof b_init, "open char readable unbonded under default policy");
    CHECK(g_att_write_cb(0x0040, h_open, 0, 0, wr_try, 1) == 0, "open char writable unbonded under default policy");
    CHECK(g_att_read_cb(0x0040, h_bond, 0, NULL, 0) == (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_INSUFFICIENT_AUTHENTICATION),
          "bond char read rejected with 0x05 (INSUFFICIENT_AUTHENTICATION) when unbonded");
    CHECK(g_att_write_cb(0x0040, h_bond, 0, 0, wr_try, 1) == ATT_ERROR_INSUFFICIENT_AUTHENTICATION,
          "bond char write rejected with 0x05 (INSUFFICIENT_AUTHENTICATION) when unbonded");

    /* Bonded peer on unencrypted link gets 0x0F (INSUFFICIENT_ENCRYPTION) to trigger LTK re-encryption */
    g_peer_bonded[0] = true; g_peer_key_sz[0] = 0;
    CHECK(g_att_read_cb(0x0040, h_bond, 0, NULL, 0) == (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_INSUFFICIENT_ENCRYPTION),
          "bond char read rejected with 0x0F when bonded but not yet encrypted");
    CHECK(g_att_write_cb(0x0040, h_bond, 0, 0, wr_try, 1) == ATT_ERROR_INSUFFICIENT_ENCRYPTION,
          "bond char write rejected with 0x0F when bonded but not yet encrypted");

    /* Ephemeral encryption without bond still rejected with 0x05 (active bond required) */
    g_peer_bonded[0] = false; g_peer_key_sz[0] = 16;
    CHECK(g_att_read_cb(0x0040, h_bond, 0, NULL, 0) == (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_INSUFFICIENT_AUTHENTICATION),
          "ephemeral encrypted peer without bond still rejected with 0x05");

    /* Actively bonded + encrypted link succeeds for both read & write */
    g_peer_bonded[0] = true; g_peer_key_sz[0] = 16;
    CHECK(g_att_read_cb(0x0040, h_bond, 0, NULL, 0) == sizeof sec_init - 1, "bond char readable when bonded + encrypted");
    CHECK(g_att_write_cb(0x0040, h_bond, 0, 0, wr_try, 1) == 0, "bond char writable when bonded + encrypted");

    /* Global bond.policy == "always" (require_bond=true) gates even open chars */
    gatt_server_set_require_bond(true);
    g_peer_bonded[1] = false; g_peer_key_sz[1] = 0;
    CHECK(g_att_read_cb(0x0041, h_open, 0, NULL, 0) == (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_INSUFFICIENT_AUTHENTICATION),
          "global require_bond gates open char with 0x05 for unbonded peer");
    CHECK(g_att_read_cb(0x0040, h_open, 0, NULL, 0) == 1, "global require_bond allows bonded+encrypted peer");
    gatt_server_set_require_bond(false);

    /* Unloading Mod A removes ONLY Mod A; System SMP and Mod B survive intact */
    CHECK(gatt_server_remove_owner(modA), "modA removed");
    CHECK(count_services() == 4, "GAP + GATT + SMP + modB remain after modA unload");
    CHECK(find_handle_u16(0xAAA1) == 0 && find_handle_u16(0xBBB1) != 0, "modA gone, modB intact");
    CHECK(gatt_server_smp_enabled(), "System SMP intact after modA unload");
}

static int g_state_cb_n;
static int g_last_state_flags;
static char g_last_state_mode[24];
static void on_periph_state_cb(int flags, const char *mode) {
    g_state_cb_n++;
    g_last_state_flags = flags;
    snprintf(g_last_state_mode, sizeof g_last_state_mode, "%s", mode ? mode : "");
}

static void test_discovery_policy_and_3layer_adv(void) {
    void *modA = (void *)(uintptr_t)0xA001;
    void *modB = (void *)(uintptr_t)0xB002;

    g_now_ms = 10000;
    g_wifi_up = false;
    g_wg_up = false;
    g_link_count = 0;
    g_adv_on = 0;
    g_state_cb_n = 0;
    g_last_state_flags = 0;
    g_last_state_mode[0] = '\0';

    gatt_server_init("btgw-adv");
    bt_peripheral_init("btgw-adv");
    bt_periph_set_state_cb(on_periph_state_cb);
    emit_hci_working();

    /* Default RECENT_BOOT (300s / 5 minutes) -> active on boot */
    CHECK(bt_adv_get_disc_mode() == BT_DISC_RECENT_BOOT && bt_adv_get_boot_timeout_s() == 300,
          "default mode is RECENT_BOOT (300s)");
    CHECK(bt_adv_is_active() && g_adv_on == 1, "default RECENT_BOOT starts advertising on boot");
    CHECK((bt_periph_state_flags() & BT_PERIPH_ST_ENABLED) != 0, "state flags show peripheral enabled in RECENT_BOOT");

    /* Explicit NEVER -> off */
    bt_adv_set_disc_mode(BT_DISC_NEVER);
    CHECK(!bt_adv_is_active() && g_adv_on == 0, "mode NEVER is off");
    CHECK((bt_periph_state_flags() & BT_PERIPH_ST_ENABLED) == 0, "state flags show peripheral disabled in NEVER");

    /* WIFI mode follows wifi_up and notifies PEX state callback on transitions */
    bt_adv_set_disc_mode(BT_DISC_WIFI);
    CHECK(!bt_adv_is_active(), "WIFI mode off when wifi down");
    int cb_before = g_state_cb_n;
    g_wifi_up = true;
    bt_peripheral_tick();
    CHECK(bt_adv_is_active() && g_adv_on == 1 && g_adv_type == 0x00, "WIFI mode starts ADV_IND when wifi up");
    CHECK(g_state_cb_n > cb_before && (g_last_state_flags & BT_PERIPH_ST_ENABLED) &&
          strcmp(g_last_state_mode, "wifi") == 0, "state cb notified when Wi-Fi turned peripheral ON");
    cb_before = g_state_cb_n;
    g_wifi_up = false;
    bt_peripheral_tick();
    CHECK(!bt_adv_is_active() && g_adv_on == 0, "WIFI mode stops when wifi drops");
    CHECK(g_state_cb_n > cb_before && !(g_last_state_flags & BT_PERIPH_ST_ENABLED),
          "state cb notified when Wi-Fi turned peripheral OFF");

    /* WIREGUARD mode follows wg_up */
    bt_adv_set_disc_mode(BT_DISC_WIREGUARD);
    CHECK(!bt_adv_is_active(), "WIREGUARD mode off when wg down");
    g_wg_up = true;
    bt_peripheral_tick();
    CHECK(bt_adv_is_active(), "WIREGUARD mode starts when wg up");
    g_wg_up = false;
    bt_peripheral_tick();
    CHECK(!bt_adv_is_active(), "WIREGUARD mode stops when wg drops");

    /* RECENT_BOOT mode: expires after timeout, restarts on connect & disconnect! */
    bt_adv_set_boot_timeout_s(60);
    bt_adv_set_disc_mode(BT_DISC_RECENT_BOOT);
    CHECK(bt_adv_is_active() && bt_adv_boot_remaining_s() == 60, "RECENT_BOOT starts with 60s remaining");
    g_now_ms += 50000;
    bt_peripheral_tick();
    CHECK(bt_adv_is_active() && bt_adv_boot_remaining_s() == 10, "50s elapsed -> 10s left");

    /* Incoming peripheral connects -> restarts timer to full 60s */
    bt_adv_on_periph_connect();
    g_now_ms += 30000;
    bt_peripheral_tick();
    CHECK(bt_adv_boot_remaining_s() == 60, "timer stays fresh while peripheral peer connected");

    /* Peer disconnects -> restarts full 60s window from disconnect time */
    bt_adv_on_periph_disconnect();
    g_now_ms += 30000;
    bt_peripheral_tick();
    CHECK(bt_adv_is_active() && bt_adv_boot_remaining_s() == 30, "30s after disconnect -> 30s left");
    g_now_ms += 31000;
    bt_peripheral_tick();
    CHECK(!bt_adv_is_active() && bt_adv_boot_remaining_s() == 0, "RECENT_BOOT expires cleanly after 60s idle");

    /* Layer 3: Composable service UUIDs + 1.5s 128-bit rotation + interval override */
    bt_adv_set_default_interval_ms(200);
    bt_adv_set_disc_mode(BT_DISC_ALWAYS);
    CHECK(bt_adv_is_active() && g_adv_imin == 320, "default 200ms == 320 units (0.625ms)");

    CHECK(bt_adv_set_interval_owner(modA, 50, 100) == 0, "PEX interval override 50..100ms");
    CHECK(g_adv_imin == 80 && g_adv_imax == 160, "override applied (80..160 units)");

    const char *err = NULL;
    CHECK(gatt_server_set_smp(true, &err), "enable SMP for Layer 3 UUID");
    CHECK(bt_adv_service_set(modA, "12345678-1234-5678-1234-56789abcdef0", true) == 0, "modA advertises 128-bit UUID");
    bt_peripheral_tick();
    bool saw_smp = scan_has_u128_prefix(g_scan_data, g_scan_len, 0x84, 0x8d);
    bool saw_mod = scan_has_u128_prefix(g_scan_data, g_scan_len, 0xf0, 0x12);
    CHECK(saw_smp || saw_mod, "Layer 3 ScanRsp carries first 128-bit UUID");
    g_now_ms += 1600;
    bt_peripheral_tick();
    bool saw_smp2 = scan_has_u128_prefix(g_scan_data, g_scan_len, 0x84, 0x8d);
    bool saw_mod2 = scan_has_u128_prefix(g_scan_data, g_scan_len, 0xf0, 0x12);
    CHECK((saw_smp && saw_mod2) || (saw_mod && saw_smp2), "128-bit UUID rotated after 1.5s");

    /* Layer 2: PEX custom adv exclusivity + non-connectable continuous mode */
    const uint8_t l2_adv[] = { 0x02, 0x01, 0x06, 0x05, 0x09, 'M', 'O', 'D', 'A' };
    CHECK(bt_adv_data_owner(modA, l2_adv, sizeof l2_adv, NULL, 0) == 0, "modA sets Layer 2 data");
    CHECK(bt_adv_config_owner(modA, 0 /* non-connectable */) == 0, "modA configures non-connectable");
    CHECK(bt_adv_start_owner(modA, 0x0080, 0x0080) == 0, "modA starts Layer 2");
    CHECK(g_adv_type == 0x03 && g_adv_len == sizeof l2_adv, "Layer 2 broadcasts ADV_NONCONN_IND");
    CHECK(bt_adv_start_owner(modB, 0x0080, 0x0080) == -16, "modB gets PEX_EBUSY while modA holds Layer 2");

    /* Layer 1: Transient arbitrary beacon burst preempts Layer 2 & restores after duration */
    const uint8_t beacon[] = { 0x05, 0xFF, 0xFF, 0xFF, 0xCA, 0xFE };
    g_link_count = CONFIG_BT_MAX_LINKS; /* even with all links full, beacon still works! */
    CHECK(bt_adv_beacon(beacon, sizeof beacon, 500, 40) == 0, "Layer 1 beacon starts");
    CHECK(g_adv_on == 1 && g_adv_type == 0x03 && g_adv_len == sizeof beacon && g_adv_data[4] == 0xCA,
          "Layer 1 preempts with ADV_NONCONN_IND arbitrary payload");
    g_link_count = 0;
    g_now_ms += 600;
    bt_peripheral_tick();
    CHECK(g_adv_on == 1 && g_adv_len == sizeof l2_adv && g_adv_data[5] == 'M',
          "Layer 2 restored automatically after beacon expires");

    /* Unloading Mod A restores Layer 3 + default interval */
    bt_adv_unload(modA);
    CHECK(g_adv_on == 1 && g_adv_type == 0x00 && g_adv_imin == 320,
          "Layer 3 + default 200ms interval restored after modA unload");
}

int main(void) {
    test_gatt_composable_and_rw();
    test_discovery_policy_and_3layer_adv();
    printf("bt_peripheral_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
