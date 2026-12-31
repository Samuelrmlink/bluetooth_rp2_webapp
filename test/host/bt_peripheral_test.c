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
static uint8_t  g_db_dummy[MAX_ATT_DB_SIZE];
static uint16_t g_db_bytes;
static uint16_t g_fake_max_db_size = MAX_ATT_DB_SIZE;
static const uint8_t *g_active_att_db;
static int g_att_server_init_count;
static int g_att_set_db_count;
static att_read_callback_t g_att_read_cb;
static att_write_callback_t g_att_write_cb;
static btstack_packet_handler_t g_att_pkt_cb;
static int g_can_send = 1;
static int g_notify_fail_once;
static int g_notify_count;
static uint16_t g_last_notify_con, g_last_notify_handle, g_last_notify_len;
static uint8_t g_last_notify_val[256];
static uint8_t g_notify_stream[8192];
static size_t  g_notify_stream_len;
static int g_ind_count;
static int g_ind_collision_count;
static uint16_t g_last_ind_con, g_last_ind_handle, g_last_ind_len;
static uint8_t g_last_ind_val[256];
static bool     g_bt_ind_active[8];
static uint16_t g_bt_ind_con[8];
static btstack_context_callback_registration_t *g_csn_cb;

static void fake_reverse_128(const uint8_t src[16], uint8_t dst[16]) {
    for (int i = 0; i < 16; i++) { dst[i] = src[15 - i]; }
}

static void fake_ind_reset(void) {
    memset(g_bt_ind_active, 0, sizeof g_bt_ind_active);
    memset(g_bt_ind_con, 0, sizeof g_bt_ind_con);
}

static void fake_ind_clear(hci_con_handle_t con) {
    for (int i = 0; i < 8; i++) {
        if (g_bt_ind_active[i] && g_bt_ind_con[i] == con) {
            g_bt_ind_active[i] = false;
            g_bt_ind_con[i] = 0;
        }
    }
}

static bool fake_ind_is_active(hci_con_handle_t con) {
    for (int i = 0; i < 8; i++) {
        if (g_bt_ind_active[i] && g_bt_ind_con[i] == con) { return true; }
    }
    return false;
}

static void fake_ind_set_active(hci_con_handle_t con) {
    for (int i = 0; i < 8; i++) {
        if (!g_bt_ind_active[i]) {
            g_bt_ind_active[i] = true;
            g_bt_ind_con[i] = con;
            return;
        }
    }
}

static void fake_att_db_set_end(void) {
    g_db_dummy[g_db_bytes]     = 0u;
    g_db_dummy[g_db_bytes + 1] = 0u;
}

static bool fake_att_db_assert_space(uint16_t sz) {
    return (uint32_t)g_db_bytes + (uint32_t)sz + 2u <= (uint32_t)g_fake_max_db_size;
}

static void fake_add_attr_u16(uint16_t uuid16, uint16_t flags, const uint8_t *data, uint16_t len) {
    uint16_t sz = (uint16_t)(8u + len);
    if (!fake_att_db_assert_space(sz)) { return; }
    little_endian_store_16(g_db_dummy, g_db_bytes, sz);     g_db_bytes += 2u;
    little_endian_store_16(g_db_dummy, g_db_bytes, flags);  g_db_bytes += 2u;
    little_endian_store_16(g_db_dummy, g_db_bytes, g_next_handle++); g_db_bytes += 2u;
    little_endian_store_16(g_db_dummy, g_db_bytes, uuid16); g_db_bytes += 2u;
    if (len && data) { memcpy(&g_db_dummy[g_db_bytes], data, len); }
    g_db_bytes = (uint16_t)(g_db_bytes + len);
    fake_att_db_set_end();
}

static void fake_add_attr_u128(const uint8_t *uuid128, uint16_t flags, const uint8_t *data, uint16_t len) {
    uint16_t sz = (uint16_t)(22u + len);
    if (!fake_att_db_assert_space(sz)) { return; }
    uint16_t f = (uint16_t)(flags | 0x0200u /* ATT_PROPERTY_UUID128 */);
    little_endian_store_16(g_db_dummy, g_db_bytes, sz);     g_db_bytes += 2u;
    little_endian_store_16(g_db_dummy, g_db_bytes, f);      g_db_bytes += 2u;
    little_endian_store_16(g_db_dummy, g_db_bytes, g_next_handle++); g_db_bytes += 2u;
    fake_reverse_128(uuid128, &g_db_dummy[g_db_bytes]);     g_db_bytes += 16u;
    if (len && data) { memcpy(&g_db_dummy[g_db_bytes], data, len); }
    g_db_bytes = (uint16_t)(g_db_bytes + len);
    fake_att_db_set_end();
}

void att_db_util_init(void) {
    memset(g_db_dummy, 0, sizeof g_db_dummy);
    g_db_dummy[0] = 0x01u; /* ATT_DB_VERSION */
    g_db_bytes = 1u;
    g_next_handle = 1u;
    fake_att_db_set_end();
}

void att_db_util_set_next_handle(uint16_t handle) {
    CHECK(handle >= g_next_handle, "att_db_util_set_next_handle monotonic");
    g_next_handle = handle;
}

uint16_t att_db_util_add_service_uuid16(uint16_t uuid16) {
    uint8_t buf[2];
    little_endian_store_16(buf, 0, uuid16);
    uint16_t h = g_next_handle;
    fake_add_attr_u16(0x2800u, ATT_PROPERTY_READ, buf, sizeof buf);
    return h;
}

uint16_t att_db_util_add_service_uuid128(const uint8_t *uuid128) {
    uint8_t buf[16];
    fake_reverse_128(uuid128, buf);
    uint16_t h = g_next_handle;
    fake_add_attr_u16(0x2800u, ATT_PROPERTY_READ, buf, sizeof buf);
    return h;
}

uint16_t att_db_util_add_characteristic_uuid16(uint16_t uuid16, uint16_t props,
                                               uint8_t rp, uint8_t wp, uint8_t *d, uint16_t dl) {
    (void)rp; (void)wp;
    uint8_t decl[5];
    decl[0] = (uint8_t)(props & 0xFFu);
    little_endian_store_16(decl, 1, (uint16_t)(g_next_handle + 1u));
    little_endian_store_16(decl, 3, uuid16);
    fake_add_attr_u16(0x2803u, ATT_PROPERTY_READ, decl, sizeof decl);
    uint16_t vh = g_next_handle;
    uint16_t flags = (uint16_t)(props & 0xFF4Eu);
    fake_add_attr_u16(uuid16, flags, d, dl);
    if (props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE)) {
        uint8_t cccd[2] = { 0, 0 };
        fake_add_attr_u16(0x2902u, ATT_PROPERTY_READ | ATT_PROPERTY_WRITE | ATT_PROPERTY_DYNAMIC, cccd, 2);
    }
    return vh;
}

uint16_t att_db_util_add_characteristic_uuid128(const uint8_t *uuid128, uint16_t props,
                                                uint8_t rp, uint8_t wp, uint8_t *d, uint16_t dl) {
    (void)rp; (void)wp;
    uint8_t decl[19];
    decl[0] = (uint8_t)(props & 0xFFu);
    little_endian_store_16(decl, 1, (uint16_t)(g_next_handle + 1u));
    fake_reverse_128(uuid128, &decl[3]);
    fake_add_attr_u16(0x2803u, ATT_PROPERTY_READ, decl, sizeof decl);
    uint16_t vh = g_next_handle;
    uint16_t flags = (uint16_t)(props & 0xFF4Eu);
    fake_add_attr_u128(uuid128, flags, d, dl);
    if (props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE)) {
        uint8_t cccd[2] = { 0, 0 };
        fake_add_attr_u16(0x2902u, ATT_PROPERTY_READ | ATT_PROPERTY_WRITE | ATT_PROPERTY_DYNAMIC, cccd, 2);
    }
    return vh;
}

uint8_t *att_db_util_get_address(void) { return g_db_dummy; }
uint16_t att_db_util_get_size(void) { return (uint16_t)(g_db_bytes + 2u); }

/* Parse the installed active ATT DB buffer into g_db[] so all test lookups
 * inspect the real double-buffered active ATT DB (never the scratch buffer). */
static void sync_active_db(const uint8_t *db) {
    g_active_att_db = db;
    memset(g_db, 0, sizeof g_db);
    g_db_n = 0;
    if (!db || db[0] != 0x01u) { return; }
    uint16_t pos = 1u;
    while (pos + 2u <= MAX_ATT_DB_SIZE) {
        uint16_t sz = little_endian_read_16(db, (int)pos);
        if (sz == 0u || sz < 8u || pos + sz > MAX_ATT_DB_SIZE) { break; }
        uint16_t flags  = little_endian_read_16(db, (int)(pos + 2u));
        uint16_t handle = little_endian_read_16(db, (int)(pos + 4u));
        bool is_128     = (flags & 0x0200u) != 0u;
        if (!is_128) {
            uint16_t u16 = little_endian_read_16(db, (int)(pos + 6u));
            uint16_t vlen = (uint16_t)(sz - 8u);
            if (u16 == 0x2800u && g_db_n < 128) {
                fake_attr_t *a = &g_db[g_db_n++];
                a->handle = handle;
                a->is_svc = true;
                if (vlen == 2u) {
                    a->uuid16 = little_endian_read_16(db, (int)(pos + 8u));
                } else if (vlen == 16u) {
                    a->is_128 = true;
                    fake_reverse_128(&db[pos + 8u], a->uuid128);
                }
            } else if (u16 == 0x2803u) {
                /* Characteristic declaration skipped in flat g_db view */
            } else if (u16 == 0x2902u && g_db_n < 128) {
                g_db[g_db_n++] = (fake_attr_t){ .handle = handle, .uuid16 = 0x2902u, .is_cccd = true };
            } else if (g_db_n < 128) {
                g_db[g_db_n++] = (fake_attr_t){ .handle = handle, .uuid16 = u16, .props = flags };
            }
        } else if (g_db_n < 128) {
            fake_attr_t *a = &g_db[g_db_n++];
            a->handle = handle;
            a->is_128 = true;
            a->props  = flags;
            fake_reverse_128(&db[pos + 6u], a->uuid128);
        }
        pos = (uint16_t)(pos + sz);
    }
}

/* Replicates BTstack att_db.c:gatt_server_get_database_hash() directly over
 * the static bytes inside g_active_att_db (verifies static 16-byte storage). */
static bool fake_read_static_db_hash(uint8_t out[16]) {
    const uint8_t *db = g_active_att_db;
    if (!db || db[0] != 0x01u) { return false; }
    uint16_t pos = 1u;
    uint16_t value_handle = 0xFFFFu;
    while (pos + 2u <= MAX_ATT_DB_SIZE) {
        uint16_t sz = little_endian_read_16(db, (int)pos);
        if (sz == 0u || sz < 8u || pos + sz > MAX_ATT_DB_SIZE) { break; }
        uint16_t flags  = little_endian_read_16(db, (int)(pos + 2u));
        uint16_t handle = little_endian_read_16(db, (int)(pos + 4u));
        if ((flags & 0x0200u) == 0u) {
            uint16_t u16  = little_endian_read_16(db, (int)(pos + 6u));
            uint16_t vlen = (uint16_t)(sz - 8u);
            if (u16 == 0x2803u && vlen == 5u &&
                little_endian_read_16(db, (int)(pos + 8u + 3u)) == 0x2B2Au) {
                value_handle = little_endian_read_16(db, (int)(pos + 8u + 1u));
            }
            if (handle == value_handle && vlen == 16u) {
                memcpy(out, &db[pos + 8u], 16u);
                return true;
            }
        }
        pos = (uint16_t)(pos + sz);
    }
    return false;
}

static uint16_t find_handle_u16(uint16_t u16) {
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && !g_db[i].is_128 && g_db[i].uuid16 == u16) {
            return g_db[i].handle;
        }
    }
    return 0;
}
static uint16_t find_svc_handle_u16(uint16_t u16) {
    for (int i = 0; i < g_db_n; i++) {
        if (g_db[i].is_svc && !g_db[i].is_128 && g_db[i].uuid16 == u16) {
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
    g_att_server_init_count++;
    g_att_read_cb = rcb;
    g_att_write_cb = wcb;
    sync_active_db(db);
}
void att_set_db(const uint8_t *db) {
    g_att_set_db_count++;
    sync_active_db(db);
}
void att_server_register_packet_handler(btstack_packet_handler_t h) { g_att_pkt_cb = h; }
int  att_server_can_send_packet_now(hci_con_handle_t con) { (void)con; return g_can_send; }
uint16_t att_server_get_mtu(hci_con_handle_t con) { (void)con; return 256; }
uint8_t att_server_notify(hci_con_handle_t con, uint16_t h, const uint8_t *v, uint16_t len) {
    if (g_notify_fail_once) {
        g_notify_fail_once = 0;
        return BTSTACK_ACL_BUFFERS_FULL;
    }
    g_notify_count++;
    g_last_notify_con = con;
    g_last_notify_handle = h;
    g_last_notify_len = len;
    if (len && len <= sizeof g_last_notify_val) { memcpy(g_last_notify_val, v, len); }
    if (len && g_notify_stream_len + len <= sizeof g_notify_stream) {
        memcpy(g_notify_stream + g_notify_stream_len, v, len);
        g_notify_stream_len += len;
    }
    return 0;
}
uint8_t att_server_indicate(hci_con_handle_t con, uint16_t h, const uint8_t *v, uint16_t len) {
    if (fake_ind_is_active(con)) {
        g_ind_collision_count++;
        return ATT_HANDLE_VALUE_INDICATION_IN_PROGRESS;
    }
    fake_ind_set_active(con);
    g_ind_count++;
    g_last_ind_con = con;
    g_last_ind_handle = h;
    g_last_ind_len = len;
    if (len && len <= sizeof g_last_ind_val) { memcpy(g_last_ind_val, v, len); }
    return 0;
}
static void sim_ind_complete(hci_con_handle_t con, uint16_t h, uint8_t status) {
    fake_ind_clear(con);
    uint8_t pkt[7] = {
        ATT_EVENT_HANDLE_VALUE_INDICATION_COMPLETE, 5, status,
        (uint8_t)(con & 0xFFu), (uint8_t)(con >> 8),
        (uint8_t)(h & 0xFFu), (uint8_t)(h >> 8)
    };
    if (g_att_pkt_cb) { g_att_pkt_cb(HCI_EVENT_PACKET, 0, pkt, sizeof pkt); }
}
uint8_t att_server_register_can_send_now_callback(btstack_context_callback_registration_t *cb, hci_con_handle_t con) {
    (void)con;
    g_csn_cb = cb;
    return 0;
}
uint8_t att_server_request_to_send_notification(btstack_context_callback_registration_t *cb, hci_con_handle_t con) {
    return att_server_register_can_send_now_callback(cb, con);
}
uint8_t att_server_request_to_send_indication(btstack_context_callback_registration_t *cb, hci_con_handle_t con) {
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
    fake_ind_reset();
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
    sim_ind_complete(0x0041, h_a_rw, 0);
    CHECK(g_ev_n == 1 && g_evs[0].kind == 28 && g_evs[0].chr == a_rw && g_evs[0].status == 0, "PEX_BT_LOCAL_IND_DONE emitted");

    /* Disconnect peer1 clears its CCCD and emits PEX_BT_LOCAL_SUB(0) */
    g_ev_n = 0;
    fake_ind_clear(0x0040);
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

static void test_gatt_conflicts_and_service_changed(void) {
    void *modA = (void *)(uintptr_t)0xA101;
    void *modB = (void *)(uintptr_t)0xB202;
    const uint8_t peer1[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x01 };
    const char *SMP_SVC = "8d53dc1d-1db7-4cd3-868b-8a527460aa84";
    const char *SMP_CHR = "da2e7828-fbce-4e01-ae9e-261174997c48";
    const char *NUS_SVC = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
    const char *NUS_RX  = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
    const char *NUS_TX  = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";
    const char *err = NULL;
    const char *rej_msg = NULL;

    memset(g_devs, 0, sizeof g_devs);
    fake_ind_reset();
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0040, .role = 1 };
    memcpy(g_devs[0].addr, peer1, 6);

    gatt_server_init("btgw-conflict");
    gatt_server_set_hooks(read_tramp, on_gatts_event);
    CHECK(gatt_server_set_smp(true, &err), "enable system SMP");
    CHECK(gatt_server_set_ws(true, &err), "enable system NUS");

    /* Verify GATT Database Hash (0x2B2A) is present, 16 bytes, non-zero, and changes on DB rebuild */
    uint16_t dh_h = find_handle_u16(0x2B2A);
    CHECK(dh_h != 0, "GATT Database Hash 0x2B2A present");
    uint8_t hash1[16] = { 0 }, hash2[16] = { 0 };
    CHECK(g_att_read_cb(0x0040, dh_h, 0, NULL, 0) == 16, "0x2B2A length probe == 16");
    CHECK(g_att_read_cb(0x0040, dh_h, 0, hash1, sizeof hash1) == 16, "0x2B2A read returns 16 bytes");
    bool hash1_nonzero = false;
    for (int i = 0; i < 16; i++) { if (hash1[i]) { hash1_nonzero = true; } }
    CHECK(hash1_nonzero, "0x2B2A Database Hash is non-zero");

    /* Subscribe peer1 to Service Changed (0x2A05): MUST NOT emit a spurious on-connect indication */
    uint16_t sc_h = find_handle_u16(0x2A05);
    CHECK(sc_h != 0, "0x2A05 present");
    g_ind_count = 0;
    g_csn_cb = NULL;
    g_can_send = 1;
    uint8_t cccd_ind[2] = { 0x02, 0x00 };
    CHECK(g_att_write_cb(0x0040, (uint16_t)(sc_h + 1), 0, 0, cccd_ind, 2) == 0, "subscribe 0x2A05");
    CHECK(g_ind_count == 0 && g_csn_cb == NULL, "no spurious on-connect Service Changed indication on CCCD write");

    /* 1. Reject reserved GAP/GATT characteristic UUIDs and active system SMP/NUS service & char UUIDs */
    CHECK(gatt_server_begin_owner(modA, &err), "modA begin");
    CHECK(!gatt_server_add_service_owner(modA, SMP_SVC, &err), "active SMP service UUID rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "SMP svc rej == SVC_EXISTS");
    CHECK(!gatt_server_add_service_owner(modA, NUS_SVC, &err), "active NUS service UUID rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "NUS svc rej == SVC_EXISTS");

    CHECK(gatt_server_add_service_owner(modA, "ccc0", &err), "modA custom service ccc0 ok");
    CHECK(gatt_server_add_chr_owner(modA, "2a00", 0x02, NULL, 0, NULL, &err) == -17, "reserved GAP Device Name 2a00 rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_CHR_EXISTS, "2a00 rej == CHR_EXISTS");
    CHECK(gatt_server_add_chr_owner(modA, "2a05", 0x20, NULL, 0, NULL, &err) == -17, "reserved GATT Service Changed 2a05 rejected");
    CHECK(gatt_server_add_chr_owner(modA, SMP_CHR, 0x04 | 0x10, NULL, 0, NULL, &err) == -17, "active system SMP chr rejected");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_CHR_EXISTS, "SMP chr rej == CHR_EXISTS");
    CHECK(gatt_server_add_chr_owner(modA, NUS_RX, 0x08, NULL, 0, NULL, &err) == -17, "active system NUS RX chr rejected");
    CHECK(gatt_server_add_chr_owner(modA, NUS_TX, 0x10, NULL, 0, NULL, &err) == -17, "active system NUS TX chr rejected");
    CHECK(gatt_server_add_chr_owner(modA, "ccc1", 0x02, NULL, 0, NULL, &err) >= 0, "modA custom chr ccc1 ok");

    /* 2. Targeted Service Changed range on PEX commit (starts AFTER system SMP+NUS handles!)
     *    and queued delivery when controller is busy (g_can_send == 0). */
    g_ind_count = 0;
    g_csn_cb = NULL;
    g_can_send = 0;
    CHECK(gatt_server_commit_owner(modA, &err), "modA commit while controller busy");
    CHECK(g_ind_count == 0 && g_csn_cb != NULL, "Service Changed queued via request_to_send when busy");
    g_can_send = 1;
    g_csn_cb->callback(g_csn_cb->context);
    CHECK(g_ind_count == 1 && g_last_ind_handle == sc_h && g_last_ind_len == 4, "queued Service Changed delivered");
    uint16_t sc_start = (uint16_t)(g_last_ind_val[0] | ((uint16_t)g_last_ind_val[1] << 8));
    uint16_t sc_end   = (uint16_t)(g_last_ind_val[2] | ((uint16_t)g_last_ind_val[3] << 8));
    uint16_t h_ccc1   = find_handle_u16(0xCCC1);
    CHECK(sc_start > sc_h + 1 && sc_start <= h_ccc1 && sc_end == 0xFFFF,
          "PEX commit Service Changed range preserves GAP/GATT/SMP/NUS handles");
    dh_h = find_handle_u16(0x2B2A);
    CHECK(dh_h != 0 && g_att_read_cb(0x0040, dh_h, 0, hash2, sizeof hash2) == 16 &&
          memcmp(hash1, hash2, 16) != 0,
          "0x2B2A Database Hash changes after runtime GATT DB rebuild");

    /* 3. Cross-owner characteristic conflict rejection (modB cannot steal modA's ccc1) */
    CHECK(gatt_server_begin_owner(modB, &err), "modB begin");
    CHECK(gatt_server_add_service_owner(modB, "ddd0", &err), "modB distinct svc ddd0 ok");
    CHECK(gatt_server_add_chr_owner(modB, "ccc1", 0x02, NULL, 0, NULL, &err) == -17,
          "modB cannot register modA's active char UUID ccc1");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_CHR_EXISTS, "cross-owner chr rej == CHR_EXISTS");

    /* 4. Disabling system SMP and NUS allows a PEX module to register and own those exact UUIDs */
    CHECK(gatt_server_set_smp(false, &err), "disable system SMP");
    CHECK(gatt_server_set_ws(false, &err), "disable system NUS");

    CHECK(gatt_server_begin_owner(modB, &err), "modB begin to claim disabled SMP + NUS");
    CHECK(gatt_server_add_service_owner(modB, SMP_SVC, &err), "modB claims SMP svc when system SMP disabled");
    int pex_smp_chr = gatt_server_add_chr_owner(modB, SMP_CHR, 0x04 | 0x08 | 0x10, NULL, 0, NULL, &err);
    CHECK(pex_smp_chr >= 0, "modB claims SMP chr when system SMP disabled");
    CHECK(gatt_server_add_service_owner(modB, NUS_SVC, &err), "modB claims NUS svc when system NUS disabled");
    int pex_nus_rx = gatt_server_add_chr_owner(modB, NUS_RX, 0x08, NULL, 0, NULL, &err);
    int pex_nus_tx = gatt_server_add_chr_owner(modB, NUS_TX, 0x10, NULL, 0, NULL, &err);
    CHECK(pex_nus_rx >= 0 && pex_nus_tx >= 0, "modB claims NUS RX/TX when system NUS disabled");
    CHECK(gatt_server_commit_owner(modB, &err), "modB commit SMP+NUS succeeds");

    /* Verify writes to PEX-owned SMP_CHR emit PEX_BT_LOCAL_WRITE instead of system SMP hijack */
    uint16_t h_pex_smp = 0;
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && g_db[i].is_128 &&
            g_db[i].uuid128[0] == 0xda && g_db[i].uuid128[1] == 0x2e && g_db[i].uuid128[15] == 0x48) {
            h_pex_smp = g_db[i].handle;
            break;
        }
    }
    CHECK(h_pex_smp != 0, "PEX-owned SMP char handle present");
    g_ev_n = 0;
    uint8_t payload[] = { 0x01, 0x02, 0x03 };
    CHECK(g_att_write_cb(0x0040, h_pex_smp, 0, 0, payload, sizeof payload) == 0, "write to PEX SMP char ok");
    CHECK(g_ev_n == 1 && g_evs[0].kind == 26 && g_evs[0].chr == pex_smp_chr,
          "write to PEX-owned SMP char delivered to PEX (not hijacked by system SMP)");

    /* 5. Re-enabling system SMP or NUS while modB holds those UUIDs MUST be rejected */
    CHECK(!gatt_server_set_smp(true, &err), "system SMP re-enable blocked while modB holds SMP UUID");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "system SMP conflict == SVC_EXISTS");
    CHECK(!gatt_server_set_ws(true, &err), "system NUS re-enable blocked while modB holds NUS UUID");
    CHECK(gatt_server_last_rej(&rej_msg) == GATTS_REJ_SVC_EXISTS, "system NUS conflict == SVC_EXISTS");

    /* 6. Once modB unloads, system SMP & NUS can be re-enabled cleanly */
    CHECK(gatt_server_remove_owner(modB), "modB removed");
    CHECK(gatt_server_set_smp(true, &err), "system SMP re-enables cleanly after modB unload");
    CHECK(gatt_server_set_ws(true, &err), "system NUS re-enables cleanly after modB unload");
    CHECK(gatt_server_remove_owner(modA), "modA removed");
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
    bool saw_smp = scan_has_u128_prefix(g_adv_data, g_adv_len, 0x84, 0x8d);
    bool saw_mod = scan_has_u128_prefix(g_adv_data, g_adv_len, 0xf0, 0x12);
    CHECK(saw_smp || saw_mod, "Layer 3 primary ADV carries first 128-bit UUID");
    g_now_ms += 1600;
    bt_peripheral_tick();
    bool saw_smp2 = scan_has_u128_prefix(g_adv_data, g_adv_len, 0x84, 0x8d);
    bool saw_mod2 = scan_has_u128_prefix(g_adv_data, g_adv_len, 0xf0, 0x12);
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

    /* Disabling SMP while NUS is enabled still advertises NUS 128-bit UUID in primary ADV */
    CHECK(gatt_server_set_smp(false, &err), "disable SMP");
    CHECK(gatt_server_set_ws(true, &err), "enable NUS");
    bt_adv_refresh();
    CHECK(scan_has_u128_prefix(g_adv_data, g_adv_len, 0x9e, 0x6e),
          "Layer 3 primary ADV advertises NUS UUID when SMP is disabled");
    CHECK(g_scan_len >= 2 && g_scan_data[1] == 0x09,
          "Layer 3 ScanRsp carries Complete Local Name");
}

static int g_ws_rx_count;
static char g_ws_last_line[1600];
static void on_ws_rx_test(uint16_t con_handle, const char *line) {
    (void)con_handle;
    g_ws_rx_count++;
    snprintf(g_ws_last_line, sizeof g_ws_last_line, "%s", line ? line : "");
}

static void test_nus_invalid_data_recovery(void) {
    const uint8_t peer[6] = { 0x44, 0x55, 0x66, 0x77, 0x88, 0x99 };
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0060, .role = 1 };
    memcpy(g_devs[0].addr, peer, 6);

    gatt_server_init("btgw-fuzz");
    gatt_server_set_ws_handler(on_ws_rx_test);
    CHECK(gatt_server_set_ws(true, &err), "enable NUS for malformed-data test");

    /* Find NUS RX handle (6e400002-b5a3-f393-e0a9-e50e24dcca9e) */
    uint16_t rx_h = 0;
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && g_db[i].is_128 &&
            (g_db[i].uuid128[0] == 0x6e && g_db[i].uuid128[1] == 0x40 &&
             g_db[i].uuid128[2] == 0x00 && g_db[i].uuid128[3] == 0x02)) {
            rx_h = g_db[i].handle;
            break;
        }
    }
    CHECK(rx_h != 0, "found NUS RX handle in ATT DB");

    g_ws_rx_count = 0;
    g_ws_last_line[0] = 0;

    /* 1. Non-zero offset rejected cleanly */
    uint8_t sample[] = "{\"id\":1}\n";
    CHECK(g_att_write_cb(0x0060, rx_h, 0, 5, sample, sizeof sample - 1) != 0,
          "NUS RX rejects non-zero offset");

    /* 2. Empty write and blank newlines do not emit bogus lines */
    uint8_t blank[] = "\r\n\n\r\n";
    CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, blank, 0) == 0, "NUS RX accepts 0-byte write safely");
    CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, blank, sizeof blank - 1) == 0, "NUS RX ignores blank newlines");
    gatt_server_ws_poll();
    CHECK(g_ws_rx_count == 0, "blank newlines emitted 0 lines");

    /* 3. Runaway unterminated line (>=1600 bytes without '\n') must reject AND auto-recover */
    uint8_t junk[200];
    memset(junk, 'A', sizeof junk);
    for (int k = 0; k < 7; k++) {
        CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, junk, sizeof junk) == 0, "NUS RX junk chunk");
    }
    CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, junk, sizeof junk) != 0, "NUS RX rejects overflow chunk 8/8");

    /* Immediately after overflow rejection, a valid command must succeed without wedging! */
    uint8_t ok_cmd[] = "{\"id\":7,\"op\":\"sys.info\"}\n";
    CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, ok_cmd, (uint16_t)(sizeof ok_cmd - 1)) == 0,
          "NUS RX recovers immediately after runaway overflow");
    gatt_server_ws_poll();
    CHECK(g_ws_rx_count == 1 && strcmp(g_ws_last_line, "{\"id\":7,\"op\":\"sys.info\"}") == 0,
          "valid command delivered cleanly after overflow");

    /* 3b. Large line (~1300 bytes, e.g. peer-forwarded smp.call) fits without truncation */
    char big[1320];
    memset(big, 'B', sizeof big);
    memcpy(big, "{\"node\":\"p1\",\"id\":8,\"b\":\"", 25);
    memcpy(big + 1300, "\"}\n", 3);
    size_t big_len = 1303;
    for (size_t off = 0; off < big_len; off += 200) {
        uint16_t n = (uint16_t)((big_len - off > 200) ? 200 : (big_len - off));
        CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, (uint8_t *)(big + off), n) == 0,
              "NUS RX accepts large line chunk");
    }
    gatt_server_ws_poll();
    CHECK(g_ws_rx_count == 2 && strlen(g_ws_last_line) == 1302 &&
          strncmp(g_ws_last_line, "{\"node\":\"p1\",\"id\":8,\"b\":\"", 25) == 0 &&
          strcmp(g_ws_last_line + 1300, "\"}") == 0,
          "large 1302-byte line delivered intact over NUS RX");

    /* 4. Embedded NUL bytes are stripped so line isn't silently truncated */
    uint8_t nul_cmd[] = { '{', '"', 'i', 'd', '"', '\0', ':', '9', '}', '\n' };
    CHECK(g_att_write_cb(0x0060, rx_h, 0, 0, nul_cmd, sizeof nul_cmd) == 0,
          "NUS RX handles embedded NUL byte safely");
    gatt_server_ws_poll();
    CHECK(g_ws_rx_count == 3 && strcmp(g_ws_last_line, "{\"id\":9}") == 0,
          "NUS RX strips embedded NUL without wedging");
}

static void test_con_handle_zero(void) {
    /* ESP32-C6 BLE 5.3 controller assigns con_handle = 0x0000 to the first link. */
    const uint8_t peer[6] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60 };
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0000, .role = 1 };
    memcpy(g_devs[0].addr, peer, 6);

    gatt_server_init("btgw-c6zero");
    CHECK(gatt_server_set_ws(true, &err), "enable NUS for con_handle=0 test");

    /* Find NUS TX (UUID 6e400003-...) value handle */
    uint16_t tx_h = 0;
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && g_db[i].is_128 &&
            g_db[i].uuid128[0] == 0x6e && g_db[i].uuid128[3] == 0x03) {
            tx_h = g_db[i].handle;
            break;
        }
    }
    CHECK(tx_h != 0, "found NUS TX handle");

    /* Subscribe peer on con_handle=0x0000 to Service Changed and NUS TX */
    uint16_t sc_h = find_handle_u16(0x2A05);
    uint8_t cccd_ind[2] = { 0x02, 0x00 };
    uint8_t cccd_not[2] = { 0x01, 0x00 };
    CHECK(g_att_write_cb(0x0000, (uint16_t)(sc_h + 1), 0, 0, cccd_ind, 2) == 0, "subscribe 0x2A05 on con=0");
    CHECK(g_att_write_cb(0x0000, (uint16_t)(tx_h + 1), 0, 0, cccd_not, 2) == 0, "subscribe NUS TX on con=0");
    CHECK(gatt_server_ws_any_sub_mask() == 0, "Pipe Protocol v2: NUS CCCD starts at strict 0x0000 default-deny");

    /* Unsubscribed NUS drops Class 3 event */
    g_notify_count = 0;
    g_csn_cb = NULL;
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"ev\":\"blocked\"}");
    if (g_csn_cb) { g_csn_cb->callback(g_csn_cb->context); }
    CHECK(g_notify_count == 0, "unsubscribed NUS con=0 drops Class 3 event");

    /* Subscribe con=0 to TOPIC_BIT_TEL -> now receives event */
    gatt_server_ws_set_sub_mask(0x0000, TOPIC_BIT_TEL);
    CHECK(gatt_server_ws_any_sub_mask() != 0, "gatt_server_ws_any_sub_mask() non-zero for con=0 after sys.sub");
    g_notify_count = 0;
    g_csn_cb = NULL;
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"ev\":\"ping\"}");
    if (g_csn_cb) { g_csn_cb->callback(g_csn_cb->context); }
    CHECK(g_notify_count == 1 && g_last_notify_con == 0x0000 && g_last_notify_handle == tx_h,
          "gatt_server_ws_emit_core delivers notification to con_handle=0");

    /* Service Changed indication on con_handle=0x0000 when SMP toggles */
    g_ind_count = 0;
    CHECK(gatt_server_set_smp(true, &err), "enable SMP triggers Service Changed on con=0");
    CHECK(g_ind_count >= 1 && g_last_ind_con == 0x0000 && g_last_ind_handle == sc_h,
          "Service Changed indication delivered to con_handle=0");

    /* Disconnect con_handle=0x0000 cleans up subscription */
    gatt_server_on_disconnect(0x0000, peer);
    CHECK(gatt_server_ws_any_sub_mask() == 0, "con_handle=0 disconnect clears NUS subscription");
}

static void on_ws_rx_priority_test(uint16_t con_handle, const char *line) {
    (void)line;
    /* Attempt unsolicited event emission while inside RPC dispatch: must be suppressed! */
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"suppressed_during_rpc\"}");
    /* Send the actual RPC reply: must succeed and be the ONLY frame delivered. */
    gatt_server_ws_send_line(con_handle, "{\"id\":42,\"ok\":true}");
}

static void test_ble_ws_tx_fifo_and_rpc_priority(void) {
    const uint8_t peer[6] = { 0x22, 0x33, 0x44, 0x55, 0x66, 0x77 };
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0050, .role = 1 };
    memcpy(g_devs[0].addr, peer, 6);

    g_now_ms = 5000;
    g_can_send = 1;
    g_notify_fail_once = 0;
    g_notify_count = 0;
    g_notify_stream_len = 0;

    gatt_server_init("btgw-fifo");
    CHECK(gatt_server_set_ws(true, &err), "enable NUS for TX FIFO test");

    uint16_t rx_h = 0, tx_h = 0;
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && g_db[i].is_128 &&
            g_db[i].uuid128[0] == 0x6e && g_db[i].uuid128[1] == 0x40) {
            if (g_db[i].uuid128[3] == 0x02) { rx_h = g_db[i].handle; }
            if (g_db[i].uuid128[3] == 0x03) { tx_h = g_db[i].handle; }
        }
    }
    CHECK(rx_h != 0 && tx_h != 0, "found NUS RX and TX handles");

    uint8_t cccd_not[2] = { 0x01, 0x00 };
    CHECK(g_att_write_cb(0x0050, (uint16_t)(tx_h + 1), 0, 0, cccd_not, 2) == 0, "subscribe NUS TX");
    gatt_server_ws_set_sub_mask(0x0050, TOPIC_BIT_TEL);

    /* 1. Queue 3 concurrent BLE-WS replies while controller cannot send (g_can_send=0). */
    g_can_send = 0;
    g_csn_cb = NULL;
    g_notify_stream_len = 0;
    char mid_line[620];
    memcpy(mid_line, "{\"id\":2,\"pad\":\"", 15);
    memset(mid_line + 15, 'X', 580);
    memcpy(mid_line + 595, "\"}", 3);
    gatt_server_ws_send_line(0x0050, "{\"id\":1,\"ok\":true}");
    gatt_server_ws_send_line(0x0050, mid_line);
    gatt_server_ws_send_line(0x0050, "{\"id\":3,\"ok\":true}");
    CHECK(g_notify_stream_len == 0 && g_csn_cb != NULL, "queued 3 replies wait for can_send_now");

    /* Unsolicited async event MUST be dropped while reply FIFO is non-empty */
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"dropped_while_fifo_busy\"}");

    /* Trigger BTSTACK_ACL_BUFFERS_FULL once mid-drain: must retry cleanly without truncation */
    g_can_send = 1;
    g_notify_fail_once = 1;
    for (int guard = 0; guard < 10 && g_csn_cb; guard++) {
        btstack_context_callback_registration_t *cb = g_csn_cb;
        g_csn_cb = NULL;
        cb->callback(cb->context);
    }
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "{\"id\":1,\"ok\":true}\n") != NULL,
          "FIFO frame 1 delivered intact");
    CHECK(strstr((const char *)g_notify_stream, mid_line) != NULL,
          "FIFO multi-chunk frame 2 delivered intact after ACL_BUFFERS_FULL retry");
    CHECK(strstr((const char *)g_notify_stream, "{\"id\":3,\"ok\":true}\n") != NULL,
          "FIFO frame 3 delivered intact");
    CHECK(strstr((const char *)g_notify_stream, "dropped_while_fifo_busy") == NULL,
          "async event suppressed while TX FIFO non-empty");

    /* 2. s_ws_in_rpc suppresses unsolicited events fired synchronously during RPC handling */
    gatt_server_set_ws_handler(on_ws_rx_priority_test);
    g_notify_stream_len = 0;
    uint8_t rpc_cmd[] = "{\"id\":42,\"op\":\"sys.ping\"}\n";
    CHECK(g_att_write_cb(0x0050, rx_h, 0, 0, rpc_cmd, (uint16_t)(sizeof rpc_cmd - 1)) == 0,
          "write RPC command");
    gatt_server_ws_poll();
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strcmp((const char *)g_notify_stream, "{\"id\":42,\"ok\":true}\n") == 0,
          "s_ws_in_rpc suppresses async event and delivers RPC reply cleanly");

    /* 3. Oversized reply (> 4096 B) emits compact too_large error with preserved id */
    static char huge[4200];
    memcpy(huge, "{\"id\":99,\"d\":\"", 14);
    memset(huge + 14, 'Z', 4150);
    memcpy(huge + 4164, "\"}", 3);
    g_notify_stream_len = 0;
    gatt_server_ws_send_line(0x0050, huge);
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "\"id\":99") != NULL &&
          strstr((const char *)g_notify_stream, "\"too_large\"") != NULL,
          "oversized reply emits compact too_large JSON error with id");

    /* 4. TX stall watchdog (> 4000 ms) marks stalled NUS link inactive, purges its
     *    wedged frames, and drains a healthy second BLE link without lockup */
    uint8_t cccd_on_b[2] = { 0x01, 0x00 };
    CHECK(g_att_write_cb(0x0051, (uint16_t)(tx_h + 1u), 0, 0, cccd_on_b, 2) == 0,
          "enable NUS TX CCCD on second link 0x0051");
    gatt_server_ws_set_sub_mask(0x0051, TOPIC_BIT_TEL);
    g_can_send = 0;
    g_csn_cb = NULL;
    g_notify_stream_len = 0;
    gatt_server_ws_send_line(0x0050, "{\"id\":101,\"wedged\":true}");
    gatt_server_ws_send_line(0x0050, "{\"id\":102,\"wedged2\":true}");
    gatt_server_ws_send_line(0x0051, "{\"id\":201,\"healthy\":true}");
    g_now_ms += 4100;
    g_can_send = 1;
    gatt_server_ws_poll();
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "101") == NULL &&
          strstr((const char *)g_notify_stream, "102") == NULL &&
          strstr((const char *)g_notify_stream, "{\"id\":201,\"healthy\":true}\n") != NULL,
          "TX stall watchdog purges dead 0x0050 and drains healthy 0x0051");

    /* 4b. Broadcast emits skip stalled 0x0050 and deliver to healthy 0x0051 */
    g_notify_stream_len = 0;
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"live\",\"v\":1}");
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "{\"evt\":\"live\",\"v\":1}\n") != NULL,
          "emit reaches healthy 0x0051 while 0x0050 is inactive");

    /* 4c. Silent 0x0051 with no incoming RX for >45 s becomes inactive even without HCI disconnect */
    g_now_ms += 45001;
    gatt_server_ws_poll();
    CHECK(gatt_server_ws_any_sub_mask() == 0,
          "silent BLE NUS link marked inactive after 45 s RX idle without disconnect");
    g_notify_stream_len = 0;
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"dropped_when_silent\"}");
    CHECK(g_notify_stream_len == 0,
          "no telemetry emitted once all BLE NUS links are inactive");

    /* 4d. Fresh NUS RX write immediately revives 0x0050 */
    uint8_t wake_cmd[] = "{\"id\":43,\"op\":\"sys.ping\"}\n";
    CHECK(g_att_write_cb(0x0050, rx_h, 0, 0, wake_cmd, (uint16_t)(sizeof wake_cmd - 1)) == 0,
          "fresh RX write on inactive 0x0050");
    CHECK(gatt_server_ws_any_sub_mask() != 0,
          "fresh RX immediately revives 0x0050 active state");
    g_notify_stream_len = 0;
    gatt_server_ws_poll();
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "{\"id\":42,\"ok\":true}\n") != NULL,
          "revived 0x0050 answers RPC cleanly");
    g_notify_stream_len = 0;
    gatt_server_ws_emit_core(TOPIC_BIT_TEL, PIPE_RATE_MED, "{\"evt\":\"resumed\",\"v\":2}");
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "{\"evt\":\"resumed\",\"v\":2}\n") != NULL,
          "revived 0x0050 receives emits again");

    /* 4e. Class 2 send_to_pipe delivers to matching epoch and rejects stale epoch */
    pipe_ref_t ble_ref = gatt_server_ws_pipe_ref(0x0050);
    CHECK(pipe_ref_valid(ble_ref), "BLE pipe_ref valid");
    g_notify_stream_len = 0;
    CHECK(gatt_server_ws_send_to_pipe(ble_ref, "{\"evt\":\"char.value\",\"rid\":7,\"data\":{}}"),
          "Class 2 send_to_pipe delivers to BLE link");
    CHECK(strstr((const char *)g_notify_stream, "\"char.value\"") != NULL,
          "Class 2 reply delivered over BLE NUS");
    pipe_ref_t bad_ref = ble_ref;
    bad_ref.epoch ^= 1u;
    CHECK(!gatt_server_ws_send_to_pipe(bad_ref, "{\"evt\":\"char.value\",\"rid\":7,\"data\":{}}"),
          "Class 2 send_to_pipe rejects stale BLE epoch");

    /* 5. gatt_server_reset_all_links clears all CCCDs and queued TX state */
    g_can_send = 0;
    gatt_server_ws_send_line(0x0050, "{\"id\":103}");
    gatt_server_reset_all_links();
    CHECK(gatt_server_ws_any_sub_mask() == 0, "gatt_server_reset_all_links clears NUS subs");
    g_can_send = 1;
}

static uint16_t find_handle_u128_prefix(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3) {
    for (int i = 0; i < g_db_n; i++) {
        if (!g_db[i].is_svc && g_db[i].is_128 &&
            g_db[i].uuid128[0] == b0 && g_db[i].uuid128[1] == b1 &&
            g_db[i].uuid128[2] == b2 && g_db[i].uuid128[3] == b3) {
            return g_db[i].handle;
        }
    }
    return 0;
}

static uint16_t find_svc_handle_u128_prefix(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3) {
    for (int i = 0; i < g_db_n; i++) {
        if (g_db[i].is_svc && g_db[i].is_128 &&
            g_db[i].uuid128[0] == b0 && g_db[i].uuid128[1] == b1 &&
            g_db[i].uuid128[2] == b2 && g_db[i].uuid128[3] == b3) {
            return g_db[i].handle;
        }
    }
    return 0;
}

static void test_pinned_handles_double_buf_and_nus_invariance(void) {
    void *pebble_ui = (void *)(uintptr_t)0xF001;
    void *modA      = (void *)(uintptr_t)0xA901;
    void *modB      = (void *)(uintptr_t)0xB902;
    const uint8_t peer[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01 };
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    fake_ind_reset();
    g_fake_max_db_size = MAX_ATT_DB_SIZE;
    g_att_server_init_count = 0;
    g_att_set_db_count = 0;
    g_ind_collision_count = 0;
    g_can_send = 1;
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0040, .role = 1 };
    memcpy(g_devs[0].addr, peer, 6);

    gatt_server_init("btgw-pin");
    gatt_server_set_hooks(read_tramp, on_gatts_event);
    gatt_server_set_ws_handler(on_ws_rx_test);

    /* (a) att_server_init called EXACTLY ONCE on boot; subsequent rebuilds use att_set_db + double buffer */
    CHECK(g_att_server_init_count == 1 && g_att_set_db_count == 0,
          "att_server_init called exactly once on initial gatt_server_init");
    const uint8_t *buf0 = g_active_att_db;
    CHECK(buf0 != NULL, "initial active ATT DB pointer non-null");

    /* Verify GAP (0x0001+) and GATT (0x0010+) pinned handles */
    uint16_t gap_svc  = find_svc_handle_u16(0x1800);
    uint16_t gap_name = find_handle_u16(0x2A00);
    uint16_t gatt_svc = find_svc_handle_u16(0x1801);
    uint16_t sc_h     = find_handle_u16(0x2A05);
    uint16_t dh_h     = find_handle_u16(0x2B2A);
    uint16_t csf_h    = find_handle_u16(0x2B29);
    CHECK(gap_svc == GATTS_HANDLE_GAP_BASE && gap_name > gap_svc && gap_name < GATTS_HANDLE_GATT_BASE,
          "GAP service pinned in 0x0001..0x000F");
    CHECK(gatt_svc == GATTS_HANDLE_GATT_BASE && sc_h > gatt_svc && dh_h > sc_h &&
          csf_h > dh_h && csf_h < GATTS_HANDLE_SMP_BASE,
          "GATT service (0x2A05 + 0x2B2A + 0x2B29) pinned in 0x0010..0x001F");

    /* Enable NUS first (with SMP disabled) -> NUS must still land at 0x0030..0x003F! */
    CHECK(gatt_server_set_ws(true, &err), "enable NUS with SMP disabled");
    CHECK(g_att_server_init_count == 1 && g_att_set_db_count == 1,
          "rebuild uses att_set_db (never second att_server_init)");
    const uint8_t *buf1 = g_active_att_db;
    CHECK(buf1 != NULL && buf1 != buf0, "double-buffered atomic swap flipped to inactive buffer");

    uint16_t nus_svc = find_svc_handle_u128_prefix(0x6e, 0x40, 0x00, 0x01);
    uint16_t nus_rx  = find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x02);
    uint16_t nus_tx  = find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x03);
    CHECK(nus_svc == GATTS_HANDLE_NUS_BASE && nus_rx > nus_svc && nus_tx > nus_rx &&
          nus_tx + 1u < GATTS_HANDLE_PEX_BASE,
          "NUS pinned in 0x0030..0x003F even when SMP is disabled");

    /* Subscribe peer to NUS TX + Service Changed, queue a NUS TX frame while controller busy */
    uint8_t cccd_ntf[2] = { 0x01, 0x00 };
    uint8_t cccd_ind[2] = { 0x02, 0x00 };
    CHECK(g_att_write_cb(0x0040, (uint16_t)(nus_tx + 1u), 0, 0, cccd_ntf, 2) == 0, "sub NUS TX");
    CHECK(g_att_write_cb(0x0040, (uint16_t)(sc_h + 1u), 0, 0, cccd_ind, 2) == 0, "sub 0x2A05");
    gatt_server_ws_set_sub_mask(0x0040, TOPIC_BIT_TEL);

    g_can_send = 0;
    g_csn_cb = NULL;
    g_notify_stream_len = 0;
    gatt_server_ws_send_line(0x0040, "{\"id\":77,\"msg\":\"queued_before_smp_and_pex\"}");
    CHECK(g_notify_stream_len == 0 && g_csn_cb != NULL, "NUS frame queued before SMP/PEX toggles");
    btstack_context_callback_registration_t *saved_nus_cb = g_csn_cb;

    /* (b) Toggle SMP ON -> SMP lands at 0x0020..0x002F, NUS handles 100% INVARIANT! */
    CHECK(gatt_server_set_smp(true, &err), "enable SMP while NUS has queued TX");
    uint16_t smp_svc = find_svc_handle_u128_prefix(0x8d, 0x53, 0xdc, 0x1d);
    uint16_t smp_chr = find_handle_u128_prefix(0xda, 0x2e, 0x78, 0x28);
    CHECK(smp_svc == GATTS_HANDLE_SMP_BASE && smp_chr > smp_svc && smp_chr + 1u < GATTS_HANDLE_NUS_BASE,
          "SMP pinned in 0x0020..0x002F");
    CHECK(find_svc_handle_u128_prefix(0x6e, 0x40, 0x00, 0x01) == nus_svc &&
          find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x02) == nus_rx &&
          find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x03) == nus_tx,
          "NUS handles 100% invariant when SMP enables");
    CHECK(g_active_att_db == buf0, "double-buffer flips back to buf0 on next rebuild");

    /* Register -> remove -> re-register pebble_ui PEX module while NUS frame is queued */
    CHECK(gatt_server_begin_owner(pebble_ui, &err), "pebble_ui begin");
    CHECK(gatt_server_add_service_owner(pebble_ui, "fe59", &err), "pebble_ui svc");
    CHECK(gatt_server_add_chr_owner(pebble_ui, "fe5a", 0x02 | 0x08 | 0x10, NULL, 0, NULL, &err) >= 0, "pebble_ui chr");
    CHECK(gatt_server_commit_owner(pebble_ui, &err), "pebble_ui commit");
    uint16_t h_peb1 = find_handle_u16(0xFE5A);
    CHECK(h_peb1 >= GATTS_HANDLE_PEX_BASE, "pebble_ui handle >= 0x0040");
    CHECK(find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x02) == nus_rx &&
          find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x03) == nus_tx &&
          find_handle_u128_prefix(0xda, 0x2e, 0x78, 0x28) == smp_chr &&
          find_handle_u16(0x2A05) == sc_h && find_handle_u16(0x2B2A) == dh_h &&
          find_handle_u16(0x2B29) == csf_h,
          "GAP/GATT/SMP/NUS handles 100% invariant after pebble_ui register");

    CHECK(gatt_server_remove_owner(pebble_ui), "pebble_ui remove");
    CHECK(find_handle_u16(0xFE5A) == 0, "pebble_ui removed from active ATT DB");
    CHECK(find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x02) == nus_rx &&
          find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x03) == nus_tx &&
          find_handle_u128_prefix(0xda, 0x2e, 0x78, 0x28) == smp_chr,
          "SMP/NUS handles 100% invariant after pebble_ui remove");

    CHECK(gatt_server_begin_owner(pebble_ui, &err), "pebble_ui re-begin");
    CHECK(gatt_server_add_service_owner(pebble_ui, "fe59", &err), "pebble_ui re-svc");
    CHECK(gatt_server_add_chr_owner(pebble_ui, "fe5a", 0x02 | 0x08 | 0x10, NULL, 0, NULL, &err) >= 0, "pebble_ui re-chr");
    CHECK(gatt_server_commit_owner(pebble_ui, &err), "pebble_ui re-commit");
    CHECK(find_handle_u16(0xFE5A) == h_peb1, "pebble_ui re-register reclaims exact same ATT handle");

    /* Disable SMP again -> NUS handles STILL 100% invariant */
    CHECK(gatt_server_set_smp(false, &err), "disable SMP while NUS queued");
    CHECK(find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x02) == nus_rx &&
          find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x03) == nus_tx &&
          find_handle_u16(0xFE5A) == h_peb1,
          "NUS and PEX handles 100% invariant when SMP disables");

    /* Drain queued NUS TX frame & send a fresh NUS RX command after all rebuilds */
    g_can_send = 1;
    saved_nus_cb->callback(saved_nus_cb->context);
    g_notify_stream[g_notify_stream_len] = '\0';
    CHECK(strstr((const char *)g_notify_stream, "queued_before_smp_and_pex") != NULL &&
          g_last_notify_handle == nus_tx,
          "queued NUS TX frame drained seamlessly on invariant handle after SMP+PEX churn");

    g_ws_rx_count = 0;
    uint8_t cmd[] = "{\"id\":88,\"op\":\"ping\"}\n";
    CHECK(g_att_write_cb(0x0040, nus_rx, 0, 0, cmd, (uint16_t)(sizeof cmd - 1)) == 0,
          "NUS RX write works seamlessly after PEX churn");
    gatt_server_ws_poll();
    CHECK(g_ws_rx_count == 1 && strcmp(g_ws_last_line, "{\"id\":88,\"op\":\"ping\"}") == 0,
          "NUS RX command delivered cleanly after PEX churn");

    CHECK(gatt_server_remove_owner(pebble_ui), "pebble_ui cleanup");

    /* (c) Two PEX modules (modA, modB): removing modA does NOT shift modB's handles! */
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "a100", &err) &&
          gatt_server_add_chr_owner(modA, "a101", 0x02 | 0x10, NULL, 0, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modA, &err), "modA registered");
    CHECK(gatt_server_begin_owner(modB, &err) &&
          gatt_server_add_service_owner(modB, "b200", &err) &&
          gatt_server_add_chr_owner(modB, "b201", 0x02 | 0x08 | 0x10, NULL, 0, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modB, &err), "modB registered");
    uint16_t h_a_svc = find_svc_handle_u16(0xA100);
    uint16_t h_a_chr = find_handle_u16(0xA101);
    uint16_t h_b_svc = find_svc_handle_u16(0xB200);
    uint16_t h_b_chr = find_handle_u16(0xB201);
    CHECK(h_a_svc == GATTS_HANDLE_PEX_BASE &&
          h_b_svc == (uint16_t)(GATTS_HANDLE_PEX_BASE + GATTS_HANDLE_PEX_STRIDE),
          "modA and modB pinned to distinct per-slot handle blocks");

    CHECK(gatt_server_remove_owner(modA), "remove modA");
    CHECK(find_handle_u16(0xA101) == 0, "modA gone");
    CHECK(find_svc_handle_u16(0xB200) == h_b_svc && find_handle_u16(0xB201) == h_b_chr,
          "removing modA does NOT shift modB handles");

    /* Re-register modA -> gets slot 0 back, modB STILL unshifted! */
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "a100", &err) &&
          gatt_server_add_chr_owner(modA, "a101", 0x02 | 0x10, NULL, 0, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modA, &err), "re-register modA");
    CHECK(find_handle_u16(0xA101) == h_a_chr && find_handle_u16(0xB201) == h_b_chr,
          "re-registering modA keeps both modA and modB handles invariant");

    /* Verify att_server_init was STILL only called once across all rebuilds */
    CHECK(g_att_server_init_count == 1 && g_att_set_db_count >= 8,
          "att_server_init called once; all rebuilds used att_set_db");
}

static void test_concurrent_indication_serialization(void) {
    void *modA = (void *)(uintptr_t)0xC001;
    void *modB = (void *)(uintptr_t)0xC002;
    const uint8_t peer[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    fake_ind_reset();
    g_fake_max_db_size = MAX_ATT_DB_SIZE;
    g_ind_collision_count = 0;
    g_can_send = 1;
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0040, .role = 1 };
    memcpy(g_devs[0].addr, peer, 6);

    gatt_server_init("btgw-ind");
    gatt_server_set_hooks(read_tramp, on_gatts_event);

    uint16_t sc_h = find_handle_u16(0x2A05);
    uint8_t cccd_ind[2] = { 0x02, 0x00 };
    CHECK(g_att_write_cb(0x0040, (uint16_t)(sc_h + 1u), 0, 0, cccd_ind, 2) == 0, "sub 0x2A05");

    /* Register modA with an indicate characteristic -> triggers 0x2A05 Service Changed IN FLIGHT */
    g_ind_count = 0;
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "d100", &err), "modA begin/svc");
    int c_ind = gatt_server_add_chr_owner(modA, "d101", 0x02 | 0x20, NULL, 0, NULL, &err);
    CHECK(c_ind >= 0 && gatt_server_commit_owner(modA, &err), "modA commit");
    CHECK(g_ind_count == 1 && g_last_ind_handle == sc_h, "0x2A05 Service Changed sent & in flight");

    uint16_t h_ind = find_handle_u16(0xD101);
    CHECK(g_att_write_cb(0x0040, (uint16_t)(h_ind + 1u), 0, 0, cccd_ind, 2) == 0, "sub d101 indicate");

    /* Case 1: While 0x2A05 is in flight, PEX gatt_server_indicate MUST return -16 (PEX_EBUSY)
     * and MUST NOT call att_server_indicate() (zero L2CAP buffer leak!). */
    const uint8_t payload[] = { 0xAA, 0xBB };
    int ind_before = g_ind_count;
    CHECK(gatt_server_indicate(modA, peer, c_ind, payload, sizeof payload) == -16,
          "PEX indicate returns -16 (PEX_EBUSY) while 0x2A05 indication is in flight");
    CHECK(g_ind_count == ind_before && g_ind_collision_count == 0,
          "att_server_indicate NOT called during in-flight 0x2A05 (0 collisions)");

    /* Complete 0x2A05 -> now PEX indicate succeeds! */
    sim_ind_complete(0x0040, sc_h, 0);
    CHECK(gatt_server_indicate(modA, peer, c_ind, payload, sizeof payload) == 1,
          "PEX indicate succeeds once 0x2A05 completes");
    CHECK(g_ind_count == ind_before + 1 && g_last_ind_handle == h_ind && g_ind_collision_count == 0,
          "PEX indication sent cleanly");

    /* Case 2: While PEX indicate is in flight, a second PEX indicate returns -16 AND
     * a PEX DB change (modB commit) defers 0x2A05 instead of colliding! */
    CHECK(gatt_server_indicate(modA, peer, c_ind, payload, sizeof payload) == -16,
          "second concurrent PEX indicate returns -16 (PEX_EBUSY)");

    g_csn_cb = NULL;
    int ind_before_sc = g_ind_count;
    CHECK(gatt_server_begin_owner(modB, &err) &&
          gatt_server_add_service_owner(modB, "d200", &err) &&
          gatt_server_add_chr_owner(modB, "d201", 0x02, NULL, 0, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modB, &err), "modB commit while PEX indication in flight");
    CHECK(g_ind_count == ind_before_sc && g_csn_cb != NULL && g_ind_collision_count == 0,
          "0x2A05 deferred while PEX indication in flight (0 collisions)");

    /* Even if BTstack invokes svc_changed_can_send_now early, it MUST still refuse to collide! */
    btstack_context_callback_registration_t *sc_cb = g_csn_cb;
    g_csn_cb = NULL;
    sc_cb->callback(sc_cb->context);
    CHECK(g_ind_count == ind_before_sc && g_csn_cb != NULL && g_ind_collision_count == 0,
          "svc_changed_can_send_now guards against in-flight indication");

    /* Complete PEX indication -> deferred 0x2A05 is re-requested and delivers cleanly! */
    g_csn_cb = NULL;
    sim_ind_complete(0x0040, h_ind, 0);
    CHECK(g_csn_cb != NULL, "deferred 0x2A05 re-scheduled upon PEX indication completion");
    sc_cb = g_csn_cb;
    g_csn_cb = NULL;
    sc_cb->callback(sc_cb->context);
    CHECK(g_ind_count == ind_before_sc + 1 && g_last_ind_handle == sc_h && g_ind_collision_count == 0,
          "deferred 0x2A05 delivered cleanly after PEX indication completed");
    uint16_t sc_start = (uint16_t)(g_last_ind_val[0] | ((uint16_t)g_last_ind_val[1] << 8));
    uint16_t sc_end   = (uint16_t)(g_last_ind_val[2] | ((uint16_t)g_last_ind_val[3] << 8));
    CHECK(sc_start == GATTS_HANDLE_PEX_BASE && sc_end == 0xFFFFu,
          "PEX Service Changed range is strictly 0x0040..0xFFFF");

    sim_ind_complete(0x0040, sc_h, 0);
    CHECK(g_ind_collision_count == 0, "zero indication collisions across full sequence");
}

static void test_db_hash_static_and_robust_caching(void) {
    void *modA = (void *)(uintptr_t)0xE001;
    const uint8_t peer[6] = { 0xAB, 0xCD, 0xEF, 0x01, 0x02, 0x03 };
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    fake_ind_reset();
    g_fake_max_db_size = MAX_ATT_DB_SIZE;
    g_can_send = 1;
    g_devs[0] = (bt_device_t){ .connected = true, .con_handle = 0x0040, .role = 1 };
    memcpy(g_devs[0].addr, peer, 6);

    gatt_server_init("btgw-rob");
    CHECK(gatt_server_set_ws(true, &err), "enable NUS");

    uint16_t sc_h   = find_handle_u16(0x2A05);
    uint16_t dh_h   = find_handle_u16(0x2B2A);
    uint16_t csf_h  = find_handle_u16(0x2B29);
    uint16_t nus_rx = find_handle_u128_prefix(0x6e, 0x40, 0x00, 0x02);
    CHECK(sc_h && dh_h && csf_h && nus_rx, "GATT 2A05/2B2A/2B29 + NUS RX present");

    /* (e1) 0x2B2A Database Hash stored statically inside g_active_att_db (16 bytes) and matches att_read_cb */
    uint8_t static_h1[16] = { 0 }, read_h1[16] = { 0 };
    CHECK(fake_read_static_db_hash(static_h1), "0x2B2A 16-byte hash present statically inside active ATT DB");
    CHECK(g_att_read_cb(0x0040, dh_h, 0, read_h1, 16) == 16 && memcmp(static_h1, read_h1, 16) == 0,
          "static 0x2B2A bytes match att_read_cb output");

    /* (e2) 0x2B29 Client Supported Features: initially 0x00, write 0x01 enables Robust Caching,
     *      clearing bit 0 back to 0x00 is rejected with ATT_ERROR_VALUE_NOT_ALLOWED (0x13). */
    uint8_t feat = 0xFF;
    CHECK(g_att_read_cb(0x0040, csf_h, 0, NULL, 0) == 1, "0x2B29 length == 1");
    CHECK(g_att_read_cb(0x0040, csf_h, 0, &feat, 1) == 1 && feat == 0x00u, "0x2B29 initially 0x00");
    uint8_t en_rob = 0x01u, dis_rob = 0x00u;
    CHECK(g_att_write_cb(0x0040, csf_h, 0, 0, &en_rob, 1) == 0, "enable Robust Caching via 0x2B29");
    CHECK(g_att_read_cb(0x0040, csf_h, 0, &feat, 1) == 1 && feat == 0x01u, "0x2B29 reads back 0x01");
    CHECK(g_att_write_cb(0x0040, csf_h, 0, 0, &dis_rob, 1) == 0x13, "clearing 0x2B29 bit 0 rejected with 0x13");

    /* Register modA -> hash changes in static ATT DB, and peer 0x0040 becomes change-unaware! */
    const uint8_t init_v[] = { 0x55 };
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "e100", &err) &&
          gatt_server_add_chr_owner(modA, "e101", 0x02 | 0x08, init_v, sizeof init_v, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modA, &err), "modA commit");

    uint8_t static_h2[16] = { 0 };
    CHECK(fake_read_static_db_hash(static_h2) && memcmp(static_h1, static_h2, 16) != 0,
          "static 0x2B2A hash inside active ATT DB changes on PEX service add");

    /* NUS RX write (< 0x0040) still works seamlessly while change-unaware for PEX! */
    uint8_t nus_cmd[] = "{\"id\":1}\n";
    CHECK(g_att_write_cb(0x0040, nus_rx, 0, 0, nus_cmd, (uint16_t)(sizeof nus_cmd - 1)) == 0,
          "NUS RX write unaffected by PEX-only change for robust-caching client");

    /* Reading PEX char returns ATT_ERROR_DATABASE_OUT_OF_SYNC (0x12) ONCE, then succeeds! */
    uint16_t h_e101 = find_handle_u16(0xE101);
    CHECK(g_att_read_cb(0x0040, h_e101, 0, NULL, 0) == (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + 0x12u),
          "change-unaware robust-caching client gets ATT_ERROR_DATABASE_OUT_OF_SYNC (0x12) once");
    CHECK(g_att_read_cb(0x0040, h_e101, 0, NULL, 0) == 1,
          "subsequent read succeeds after one 0x12 response");

    /* Another PEX change -> reading 0x2B2A restores change-aware state without 0x12! */
    CHECK(gatt_server_remove_owner(modA), "remove modA triggers second DB change");
    uint8_t static_h3[16] = { 0 };
    CHECK(fake_read_static_db_hash(static_h3) && memcmp(static_h2, static_h3, 16) != 0 &&
          memcmp(static_h1, static_h3, 16) == 0,
          "static 0x2B2A hash reverts deterministically when modA removed");

    /* Re-add modA, then read 0x2B2A -> next PEX write succeeds directly (no 0x12)! */
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "e100", &err) &&
          gatt_server_add_chr_owner(modA, "e101", 0x02 | 0x08, init_v, sizeof init_v, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modA, &err), "re-add modA");
    uint8_t read_h2[16] = { 0 };
    CHECK(g_att_read_cb(0x0040, dh_h, 0, read_h2, 16) == 16 && memcmp(read_h2, static_h2, 16) == 0,
          "reading 0x2B2A returns updated hash and marks client change-aware");
    uint8_t wv = 0x77;
    CHECK(g_att_write_cb(0x0040, find_handle_u16(0xE101), 0, 0, &wv, 1) == 0,
          "PEX write succeeds without 0x12 after reading 0x2B2A");

    /* Subscribe to 0x2A05 -> PEX change + 0x2A05 confirm also restores change-aware state! */
    uint8_t cccd_ind[2] = { 0x02, 0x00 };
    CHECK(g_att_write_cb(0x0040, (uint16_t)(sc_h + 1u), 0, 0, cccd_ind, 2) == 0, "sub 0x2A05");
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "e100", &err) &&
          gatt_server_add_chr_owner(modA, "e101", 0x02 | 0x08, init_v, sizeof init_v, NULL, &err) >= 0 &&
          gatt_server_add_chr_owner(modA, "e102", 0x02, init_v, sizeof init_v, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modA, &err), "modA update triggers 0x2A05");
    sim_ind_complete(0x0040, sc_h, 0);
    CHECK(g_att_read_cb(0x0040, find_handle_u16(0xE102), 0, NULL, 0) == 1,
          "confirming 0x2A05 marks client change-aware (no 0x12)");
}

static void test_att_db_overflow_preserves_active_db(void) {
    void *modA = (void *)(uintptr_t)0xF101;
    void *modB = (void *)(uintptr_t)0xF202;
    const char *err = NULL;

    memset(g_devs, 0, sizeof g_devs);
    fake_ind_reset();
    g_fake_max_db_size = MAX_ATT_DB_SIZE;
    g_att_server_init_count = 0;
    g_att_set_db_count = 0;

    gatt_server_init("btgw-ovf");
    CHECK(gatt_server_set_ws(true, &err), "enable NUS");
    CHECK(gatt_server_begin_owner(modA, &err) &&
          gatt_server_add_service_owner(modA, "f100", &err) &&
          gatt_server_add_chr_owner(modA, "f101", 0x02 | 0x10, NULL, 0, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modA, &err), "modA baseline commit succeeds");

    /* Snapshot the entire active ATT DB buffer and metadata before triggering overflow */
    const uint8_t *active_before = g_active_att_db;
    uint16_t size_before = gatt_server_db_size();
    int set_db_before = g_att_set_db_count;
    uint8_t snap[MAX_ATT_DB_SIZE];
    memcpy(snap, active_before, sizeof snap);
    uint8_t hash_before[16] = { 0 };
    CHECK(fake_read_static_db_hash(hash_before), "baseline hash valid");

    /* Tighten fake ATT DB limit so adding modB overflows MID-characteristic (after decl fits!) */
    g_fake_max_db_size = (uint16_t)(size_before + 30u);

    CHECK(gatt_server_begin_owner(modB, &err) &&
          gatt_server_add_service_owner(modB, "f200", &err) &&
          gatt_server_add_chr_owner(modB, "f201", 0x02 | 0x10, NULL, 0, NULL, &err) >= 0,
          "modB staged");
    CHECK(!gatt_server_commit_owner(modB, &err), "modB commit fails cleanly on ATT DB overflow");
    CHECK(gatt_server_last_rej(NULL) == GATTS_REJ_FULL, "overflow reports GATTS_REJ_FULL");

    /* (f) Active ATT DB pointer, size, hash, and EVERY SINGLE BYTE must be 100% untouched! */
    CHECK(g_active_att_db == active_before, "active ATT DB pointer NOT swapped on overflow");
    CHECK(g_att_set_db_count == set_db_before, "att_set_db NOT called on overflow");
    CHECK(gatt_server_db_size() == size_before, "gatt_server_db_size() still reports active DB size");
    CHECK(memcmp(g_active_att_db, snap, size_before) == 0,
          "active ATT DB bytes 100% identical after aborted overflow rebuild");
    CHECK(find_handle_u16(0xF101) != 0 && find_handle_u16(0xF201) == 0,
          "modA intact and failed modB absent from active DB");
    uint8_t hash_after[16] = { 0 };
    CHECK(fake_read_static_db_hash(hash_after) && memcmp(hash_before, hash_after, 16) == 0,
          "static 0x2B2A Database Hash unchanged after aborted overflow");

    /* Restore normal limit -> subsequent commit works cleanly! */
    g_fake_max_db_size = MAX_ATT_DB_SIZE;
    CHECK(gatt_server_begin_owner(modB, &err) &&
          gatt_server_add_service_owner(modB, "f200", &err) &&
          gatt_server_add_chr_owner(modB, "f201", 0x02 | 0x10, NULL, 0, NULL, &err) >= 0 &&
          gatt_server_commit_owner(modB, &err), "modB succeeds once space available");
    CHECK(find_handle_u16(0xF101) != 0 && find_handle_u16(0xF201) != 0,
          "both modA and modB present after recovery");
}

int main(void) {
    test_gatt_composable_and_rw();
    test_gatt_conflicts_and_service_changed();
    test_discovery_policy_and_3layer_adv();
    test_nus_invalid_data_recovery();
    test_con_handle_zero();
    test_ble_ws_tx_fifo_and_rpc_priority();
    test_pinned_handles_double_buf_and_nus_invariance();
    test_concurrent_indication_serialization();
    test_db_hash_static_and_robust_caching();
    test_att_db_overflow_preserves_active_db();
    printf("bt_peripheral_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
