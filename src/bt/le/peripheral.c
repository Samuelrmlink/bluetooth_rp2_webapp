/*
 * BLE peripheral advertising scheduler & discovery policy engine (BTstack).
 *
 * 3-layer advertising priority:
 *   Layer 1: Transient arbitrary non-connectable beacon burst (bt_adv_beacon)
 *            - emits ADV_NONCONN_IND (0x03) for duration_ms, then restores L2/L3.
 *   Layer 2: PEX module continuous custom advertising (single owner)
 *            - supports ADV_IND (connectable) or ADV_NONCONN_IND, auto-restart,
 *              and optional System SMP UUID injection in ScanRsp.
 *   Layer 3: System composable advertising (gated by discovery policy:
 *            never | always | wifi | wireguard | recent_boot)
 *            - packs Flags + GAP Device Name + System SMP UUID (if enabled) +
 *              any PEX-requested advertised service UUIDs, rotating cleanly
 *              across multiple 128-bit UUIDs every 1.5 s.
 */
#include "bt/le/peripheral.h"

#include <stdio.h>
#include <string.h>

#include "api/ops.h"
#include "autoconf.h"
#include "btstack.h"
#include "bt/le/gattserver.h"
#ifndef BTGW_PERIPH_HOST_TEST
#include "bt/registry.h"
#endif

#ifndef BTGW_PERIPH_HOST_TEST
#include "pico/time.h"
#include "launch.h"
#include "bt/le/central.h"
static uint32_t periph_now_ms(void) { return to_ms_since_boot(get_absolute_time()); }
static bool     periph_wifi_up(void) { return launch_gate_wifi_up(); }
#if CONFIG_NET_WIREGUARD
static bool     periph_wg_up(void)   { return launch_gate_wg_up(); }
#endif
static int      periph_link_count(void) { return le_link_count(); }
#else
extern uint32_t periph_test_now_ms(void);
extern bool     periph_test_wifi_up(void);
extern bool     periph_test_wg_up(void);
extern int      periph_test_link_count(void);
static uint32_t periph_now_ms(void)     { return periph_test_now_ms(); }
static bool     periph_wifi_up(void)    { return periph_test_wifi_up(); }
static bool     periph_wg_up(void)      { return periph_test_wg_up(); }
static int      periph_link_count(void) { return periph_test_link_count(); }
#endif

#if !defined(BTGW_PERIPH_HOST_TEST) && !defined(BTGW_TEST_BTSTACK_H)
#define PERIPH_HAVE_PUB_ADDR_HCI 1
#else
#define PERIPH_HAVE_PUB_ADDR_HCI 0
#endif

#ifndef CONFIG_BT_MAX_LINKS
#define CONFIG_BT_MAX_LINKS 4
#endif

#ifndef HCI_OPCODE_HCI_LE_SET_ADVERTISING_ENABLE
#define HCI_OPCODE_HCI_LE_SET_ADVERTISING_ENABLE 0x200Au
#endif
#ifndef HCI_SUBEVENT_LE_ADVERTISING_SET_TERMINATED
#define HCI_SUBEVENT_LE_ADVERTISING_SET_TERMINATED 0x12u
#endif

#define ADV_INT_LO       0x0020u  /* 20 ms */
#define ADV_INT_HI       0x4000u  /* 10.24 s */
#define ADV_ROTATE_MS    1500u
#define ADV_RETRY_MIN_MS 250u
#define ADV_RETRY_MAX_MS 1000u
#define ADV_SVC_MAX      8

/* MCUmgr SMP 128-bit UUID in LE wire order: 8d53dc1d-1db7-4cd3-868b-8a527460aa84 */
static const uint8_t SMP_UUID128_LE[16] = {
    0x84, 0xaa, 0x60, 0x74, 0x52, 0x8a, 0x8b, 0x86,
    0xd3, 0x4c, 0xb7, 0x1d, 0x1d, 0xdc, 0x53, 0x8d
};

/* Nordic UART Service (BLE-WS) 128-bit UUID in LE wire order: 6e400001-b5a3-f393-e0a9-e50e24dcca9e */
static const uint8_t NUS_UUID128_LE[16] = {
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e
};

typedef struct {
    bool     used;
    void    *owner;
    bool     is_128;
    uint16_t u16;
    uint8_t  u128[16]; /* LE wire order */
} adv_svc_t;

static btstack_packet_callback_registration_t s_hci;
static char     s_name[30];
static int      s_hci_up;
static int      s_adv_on;
static bool     s_adv_want_on;
static uint32_t s_adv_retry_at_ms;
static uint16_t s_adv_retry_backoff_ms;

/* Discovery policy (Layer 3): new boards default to 5 minutes after boot. */
static bt_disc_mode_t s_disc_mode     = BT_DISC_RECENT_BOOT;
static uint32_t       s_boot_timeout_s = BT_BOOT_TIMEOUT_DEF_S;
static uint32_t       s_boot_deadline_ms;
static bool           s_boot_armed;
static int            s_periph_links;
static uint16_t       s_default_adv_ms = BT_ADV_INT_DEF_MS;

/* Runtime interval override (from PEX module) */
static void          *s_int_owner;
static uint16_t       s_int_min_units;
static uint16_t       s_int_max_units;

/* Composable advertised service UUIDs (Layer 3) */
static adv_svc_t      s_adv_svcs[ADV_SVC_MAX];
static uint8_t        s_rot_idx;
static uint32_t       s_rot_ms;

/* Layer 2: PEX custom continuous advertising */
static void          *s_adv_owner;
static uint8_t        s_custom_adv[31];
static uint8_t        s_custom_scan[31];
static uint8_t        s_custom_adv_len;
static uint8_t        s_custom_scan_len;
static int            s_have_custom;
static int            s_user_start;
static int            s_user_hold;
static uint32_t       s_custom_flags = BT_ADV_F_CONNECTABLE | BT_ADV_F_AUTO_RESTART;
static uint16_t       s_custom_imin;
static uint16_t       s_custom_imax;

/* Layer 1: Transient arbitrary non-connectable beacon burst */
static bool           s_beacon_active;
static uint8_t        s_beacon_data[31];
static uint8_t        s_beacon_len;
static uint16_t       s_beacon_units;
static uint32_t       s_beacon_end_ms;

/* Current programmed buffers (BTstack requires persistent pointers during set_data) */
static uint8_t        s_cur_adv[31];
static uint8_t        s_cur_scan[31];
static uint8_t        s_cur_adv_len;
static uint8_t        s_cur_scan_len;
static uint8_t        s_cur_type;
static uint16_t       s_cur_imin;
static uint16_t       s_cur_imax;

static void           *s_bd_addr_owner;
static bool            s_bd_addr_modified;
static bool            s_rand_addr_active;

#if PERIPH_HAVE_PUB_ADDR_HCI
/* Pending public BD_ADDR update (0xFC01 Write BD_ADDR -> 0x1009 Read BD_ADDR). */
#define HCI_OPCODE_WRITE_BD_ADDR_VENDOR 0xFC01u
#define PUB_ADDR_TIMEOUT_MS             1500u
static const hci_cmd_t s_hci_write_bd_addr = { HCI_OPCODE_WRITE_BD_ADDR_VENDOR, "B" };
static uint8_t         s_pub_addr_state; /* 0=idle, 1=send_wr, 2=wait_wr, 3=send_rd, 4=wait_rd */
static uint8_t         s_pub_addr[6];
static uint32_t        s_pub_addr_ts_ms;
static uint8_t         s_factory_bd_addr[6];
static bool            s_have_factory_bd_addr;
#endif

static bt_periph_state_cb_t s_state_cb;
static int                  s_last_state_flags = -1;
static bt_disc_mode_t       s_last_state_mode  = BT_DISC_NEVER;

static uint16_t ms_to_adv_units(uint16_t ms) {
    uint32_t u = ((uint32_t)ms * 1600u + 500u) / 1000u;
    if (u < ADV_INT_LO) { u = ADV_INT_LO; }
    if (u > ADV_INT_HI) { u = ADV_INT_HI; }
    return (uint16_t)u;
}

static bool parse_uuid_le(const char *s, bool *is_128, uint16_t *u16, uint8_t u128[16]) {
    if (!s) { return false; }
    size_t n = strlen(s);
    if (n == 4) {
        unsigned v = 0;
        if (sscanf(s, "%4x", &v) != 1) { return false; }
        *is_128 = false;
        *u16 = (uint16_t)v;
        return true;
    }
    if (n == 36) {
        unsigned b[16];
        int got = sscanf(s, "%2x%2x%2x%2x-%2x%2x-%2x%2x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                         &b[0],&b[1],&b[2],&b[3],&b[4],&b[5],&b[6],&b[7],
                         &b[8],&b[9],&b[10],&b[11],&b[12],&b[13],&b[14],&b[15]);
        if (got != 16) { return false; }
        for (int i = 0; i < 16; i++) { u128[i] = (uint8_t)b[15 - i]; }
        *is_128 = true;
        *u16 = 0;
        return true;
    }
    return false;
}

const char *bt_disc_mode_name(bt_disc_mode_t mode) {
    switch (mode) {
    case BT_DISC_ALWAYS:      return "always";
    case BT_DISC_WIFI:        return "wifi";
    case BT_DISC_WIREGUARD:   return "wireguard";
    case BT_DISC_RECENT_BOOT: return "recent_boot";
    case BT_DISC_NEVER:
    default:                  return "never";
    }
}

bool bt_disc_mode_parse(const char *str, bt_disc_mode_t *out) {
    if (!str || !out) { return false; }
    if (strcmp(str, "never") == 0)       { *out = BT_DISC_NEVER;       return true; }
    if (strcmp(str, "always") == 0)      { *out = BT_DISC_ALWAYS;      return true; }
    if (strcmp(str, "wifi") == 0)        { *out = BT_DISC_WIFI;        return true; }
    if (strcmp(str, "wireguard") == 0)   { *out = BT_DISC_WIREGUARD;   return true; }
    if (strcmp(str, "recent_boot") == 0) { *out = BT_DISC_RECENT_BOOT; return true; }
    return false;
}

static void arm_boot_timer(uint32_t now) {
    s_boot_deadline_ms = now + s_boot_timeout_s * 1000u;
    s_boot_armed = true;
}

static bool policy_allows_layer3(uint32_t now) {
    switch (s_disc_mode) {
    case BT_DISC_NEVER:
        return false;
    case BT_DISC_ALWAYS:
        return true;
    case BT_DISC_WIFI:
        return periph_wifi_up();
    case BT_DISC_WIREGUARD:
#if CONFIG_NET_WIREGUARD || defined(BTGW_PERIPH_HOST_TEST)
        return periph_wg_up();
#else
        return false;
#endif
    case BT_DISC_RECENT_BOOT:
        if (!s_boot_armed) { arm_boot_timer(now); }
        if (s_periph_links > 0) {
            /* Keep timer fresh while a peripheral peer is connected. */
            s_boot_deadline_ms = now + s_boot_timeout_s * 1000u;
            return true;
        }
        return (int32_t)(s_boot_deadline_ms - now) > 0;
    default:
        return false;
    }
}

/* Collect active Layer-3 128-bit UUIDs (System SMP + System NUS + PEX-requested) for rotation. */
static int collect_u128_list(const uint8_t *ptrs[ADV_SVC_MAX + 2]) {
    int n = 0;
    if (gatt_server_smp_enabled()) {
        ptrs[n++] = SMP_UUID128_LE;
    }
    if (gatt_server_ws_enabled()) {
        ptrs[n++] = NUS_UUID128_LE;
    }
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (!s_adv_svcs[i].used || !s_adv_svcs[i].is_128) { continue; }
        bool dup = false;
        for (int k = 0; k < n; k++) {
            if (memcmp(ptrs[k], s_adv_svcs[i].u128, 16) == 0) { dup = true; break; }
        }
        if (!dup && n < ADV_SVC_MAX + 2) { ptrs[n++] = s_adv_svcs[i].u128; }
    }
    return n;
}

/* Build composable Layer-3 ADV + ScanRsp:
 * ADV:     Flags (3 B) + 16-bit service UUID list (if any) + Complete/Short Name (if room)
 * ScanRsp: 128-bit service UUID (rotated if > 1) + Complete Local Name (if not in ADV) */
static void build_layer3_payloads(uint8_t adv[31], uint8_t *adv_len,
                                  uint8_t scan[31], uint8_t *scan_len) {
    uint8_t al = 0, sl = 0;
    /* Always advertise LE General Discoverable + BR/EDR Not Supported (0x06)
     * in BLE ADV packets. Classic SPP/NAP discovery uses BR/EDR Inquiry/Page
     * Scan, not BLE adverts; leaving BR/EDR Not Supported clear (0x02) causes
     * dual-mode centrals like Linux BlueZ to attempt a BR/EDR ACL connection
     * to the public BD_ADDR when connecting to BLE GATT, timing out whenever
     * Classic page scan is off. */
    uint8_t flags = 0x06;
    adv[al++] = 2;
    adv[al++] = BLUETOOTH_DATA_TYPE_FLAGS;
    adv[al++] = flags;

    /* Pack any 16-bit advertised service UUIDs into ADV (2 bytes each). */
    uint16_t u16s[ADV_SVC_MAX];
    int nu16 = 0;
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (!s_adv_svcs[i].used || s_adv_svcs[i].is_128) { continue; }
        bool dup = false;
        for (int k = 0; k < nu16; k++) { if (u16s[k] == s_adv_svcs[i].u16) { dup = true; break; } }
        if (!dup) { u16s[nu16++] = s_adv_svcs[i].u16; }
    }
    if (nu16 > 0) {
        int fit = (31 - al - 2) / 2;
        if (fit > nu16) { fit = nu16; }
        if (fit > 0) {
            adv[al++] = (uint8_t)(1 + fit * 2);
            adv[al++] = (fit == nu16) ? 0x03 : 0x02; /* Complete / Incomplete 16-bit UUIDs */
            for (int i = 0; i < fit; i++) {
                adv[al++] = (uint8_t)(u16s[i] & 0xFFu);
                adv[al++] = (uint8_t)(u16s[i] >> 8);
            }
        }
    }

    const char *nm = gatt_server_get_name();
    if (!nm || !*nm) { nm = s_name; }
    size_t nlen = strlen(nm);

    const uint8_t *u128s[ADV_SVC_MAX + 2];
    int nu128 = collect_u128_list(u128s);

    if (nu128 > 0) {
        /* Place active 128-bit UUID (18 B) in primary ADV when it fits (Flags 3 B +
         * 18 B = 21 B <= 31 B), matching ESP32 / Nordic / Zephyr so passive/filtered
         * Web Bluetooth scans match immediately, and put Complete Local Name in ScanRsp.
         * Fall back to ScanRsp only if many 16-bit UUIDs already filled ADV. */
        uint8_t pick = (uint8_t)(s_rot_idx % (uint8_t)nu128);
        uint8_t adt128 = (nu128 == 1) ? 0x07 : 0x06; /* Complete / Incomplete 128-bit UUID */
        if (al + 18 <= 31) {
            adv[al++] = 17;
            adv[al++] = adt128;
            memcpy(adv + al, u128s[pick], 16);
            al = (uint8_t)(al + 16);

            /* Pack Shortened (or Complete if it fits) Local Name into remaining
             * primary ADV bytes so passive scans see the name immediately, while
             * ScanRsp still carries the full Complete Local Name. */
            if (nlen > 0 && al + 3 <= 31) {
                size_t avail = (size_t)(31 - al - 2);
                bool trunc = nlen > avail;
                size_t take = trunc ? avail : nlen;
                adv[al++] = (uint8_t)(take + 1);
                adv[al++] = trunc ? BLUETOOTH_DATA_TYPE_SHORTENED_LOCAL_NAME
                                  : BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME;
                memcpy(adv + al, nm, take);
                al = (uint8_t)(al + take);
            }

            if (nlen > 29) { nlen = 29; }
            if (nlen > 0) {
                scan[sl++] = (uint8_t)(nlen + 1);
                scan[sl++] = BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME;
                memcpy(scan + sl, nm, nlen);
                sl = (uint8_t)(sl + nlen);
            }
        } else {
            scan[sl++] = 17;
            scan[sl++] = adt128;
            memcpy(scan + sl, u128s[pick], 16);
            sl = (uint8_t)(sl + 16);

            if (nlen > 0 && al + 3 <= 31) {
                size_t avail = (size_t)(31 - al - 2);
                bool trunc = nlen > avail;
                size_t take = trunc ? avail : nlen;
                adv[al++] = (uint8_t)(take + 1);
                adv[al++] = trunc ? BLUETOOTH_DATA_TYPE_SHORTENED_LOCAL_NAME
                                  : BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME;
                memcpy(adv + al, nm, take);
                al = (uint8_t)(al + take);
            }
        }
    } else {
        /* No 128-bit UUIDs: put Complete Local Name in ScanRsp (legacy default shape). */
        if (nlen > 29) { nlen = 29; }
        if (nlen > 0) {
            scan[sl++] = (uint8_t)(nlen + 1);
            scan[sl++] = BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME;
            memcpy(scan + sl, nm, nlen);
            sl = (uint8_t)(sl + nlen);
        }
    }

    *adv_len  = al;
    *scan_len = sl;
}

static void program_adv(uint8_t adv_type, uint16_t imin, uint16_t imax,
                        const uint8_t *adv, uint8_t adv_len,
                        const uint8_t *scan, uint8_t scan_len, bool force_restart) {
    if (!s_hci_up) { return; }
    if (imax <= imin) {
        uint32_t hi = (uint32_t)imin + 32u; /* +20 ms slack for Wi-Fi/BLE coex */
        imax = (hi > ADV_INT_HI) ? (uint16_t)ADV_INT_HI : (uint16_t)hi;
    }
    bool adv_changed  = !s_adv_on || force_restart || s_cur_adv_len != adv_len ||
                        (adv_len > 0 && memcmp(s_cur_adv, adv, adv_len) != 0);
    bool scan_changed = !s_adv_on || force_restart || s_cur_scan_len != scan_len ||
                        (scan_len > 0 && memcmp(s_cur_scan, scan, scan_len) != 0);
    bool params_same  = s_adv_on && !force_restart &&
                        s_cur_type == adv_type && s_cur_imin == imin && s_cur_imax == imax;
    if (params_same && !adv_changed && !scan_changed) { return; }

    if (adv_len)  { memcpy(s_cur_adv, adv, adv_len); }
    if (scan_len) { memcpy(s_cur_scan, scan, scan_len); }
    s_cur_adv_len  = adv_len;
    s_cur_scan_len = scan_len;
    s_cur_type     = adv_type;
    s_cur_imin     = imin;
    s_cur_imax     = imax;

    if (params_same) {
        /* Update only changed ADV / ScanRsp buffers in-place without restarting. */
        if (adv_changed)  { gap_advertisements_set_data(adv_len, s_cur_adv); }
        if (scan_changed) { gap_scan_response_set_data(scan_len, s_cur_scan); }
        return;
    }

    /* Do not call gap_advertisements_enable(0) synchronously before enable(1):
     * calling gap_advertisements_set_params() queues LE_ADVERTISEMENT_TASKS_SET_PARAMS
     * so BTstack's hci_run() executes Enable(0) -> Set_Params -> Set_Data -> Enable(1)
     * as a clean sequenced HCI state machine. */
    static bd_addr_t none;
    s_adv_want_on = true;
    s_adv_retry_at_ms = 0;
    gap_advertisements_set_params(imin, imax, adv_type, 0, none, 0x07, 0);
    gap_advertisements_set_data(adv_len, s_cur_adv);
    gap_scan_response_set_data(scan_len, s_cur_scan);
    gap_advertisements_enable(1);
    s_adv_on = 1;
}

static void disable_adv_now(void) {
    s_adv_want_on = false;
    s_adv_retry_at_ms = 0;
    s_adv_retry_backoff_ms = 0;
    if (s_hci_up) {
        gap_advertisements_enable(0);
    }
    s_adv_on = 0;
}

static void notify_state_if_changed(void) {
    int flags = bt_periph_state_flags();
    if (flags == s_last_state_flags && s_disc_mode == s_last_state_mode) { return; }
    s_last_state_flags = flags;
    s_last_state_mode  = s_disc_mode;
    if (s_state_cb) {
        s_state_cb(flags, bt_disc_mode_name(s_disc_mode));
    }
}

/* Reconcile Layers 1 -> 2 -> 3 with current controller & link state. */
static void reconcile_adv(bool force_restart) {
    if (!s_hci_up) {
        notify_state_if_changed();
        return;
    }
#if PERIPH_HAVE_PUB_ADDR_HCI
    if (s_pub_addr_state != 0) {
        return;
    }
#endif
    uint32_t now = periph_now_ms();

    /* Layer 1: Transient arbitrary non-connectable beacon burst (works even when all links full!) */
    if (s_beacon_active) {
        if ((int32_t)(s_beacon_end_ms - now) <= 0) {
            s_beacon_active = false;
        } else {
            program_adv(0x03 /* ADV_NONCONN_IND */, s_beacon_units, s_beacon_units,
                        s_beacon_data, s_beacon_len, NULL, 0, force_restart);
            notify_state_if_changed();
            return;
        }
    }

    int total_links = periph_link_count();
    if (s_periph_links > total_links) {
        total_links = s_periph_links;
    }
    bool slot_free = total_links < CONFIG_BT_MAX_LINKS;
    uint16_t def_u = ms_to_adv_units(s_default_adv_ms);
    uint16_t base_min = s_int_min_units ? s_int_min_units : def_u;
    uint16_t base_max = s_int_max_units ? s_int_max_units : def_u;
    if (base_max < base_min) { base_max = base_min; }

    /* Layer 2: PEX module custom advertising */
    if (s_user_start) {
        bool connectable = (s_custom_flags & BT_ADV_F_CONNECTABLE) != 0;
        if (connectable && !slot_free) {
            disable_adv_now();
            notify_state_if_changed();
            return;
        }
        uint16_t imin = s_custom_imin ? s_custom_imin : base_min;
        uint16_t imax = s_custom_imax ? s_custom_imax : base_max;
        if (imax < imin) { imax = imin; }
        uint8_t adv[31], scan[31];
        uint8_t al = 0, sl = 0;
        if (s_have_custom) {
            al = s_custom_adv_len;
            sl = s_custom_scan_len;
            if (al) { memcpy(adv, s_custom_adv, al); }
            if (sl) { memcpy(scan, s_custom_scan, sl); }
            if ((s_custom_flags & BT_ADV_F_INCLUDE_SMP) && gatt_server_smp_enabled() && sl + 18 <= 31) {
                scan[sl++] = 17;
                scan[sl++] = 0x07;
                memcpy(scan + sl, SMP_UUID128_LE, 16);
                sl = (uint8_t)(sl + 16);
            }
        } else {
            build_layer3_payloads(adv, &al, scan, &sl);
        }
        program_adv(connectable ? 0x00 /* ADV_IND */ : 0x03 /* ADV_NONCONN_IND */,
                    imin, imax, adv, al, scan, sl, force_restart);
        notify_state_if_changed();
        return;
    }

    /* Layer 3: System composable advertising (gated by discovery policy) */
    if (!s_user_hold && policy_allows_layer3(now) && slot_free) {
        uint8_t adv[31], scan[31];
        uint8_t al = 0, sl = 0;
        build_layer3_payloads(adv, &al, scan, &sl);
        program_adv(0x00 /* ADV_IND */, base_min, base_max, adv, al, scan, sl, force_restart);
        notify_state_if_changed();
        return;
    }

    disable_adv_now();
    notify_state_if_changed();
}

#if PERIPH_HAVE_PUB_ADDR_HCI
static void pump_pub_addr(void) {
    if (!s_hci_up || s_pub_addr_state == 0) { return; }
    uint32_t now = periph_now_ms();
    if ((uint32_t)(now - s_pub_addr_ts_ms) >= PUB_ADDR_TIMEOUT_MS) {
        printf("bt: public BD_ADDR update timed out in state %u\n", (unsigned)s_pub_addr_state);
        s_pub_addr_state = 0;
        reconcile_adv(true);
        return;
    }
    if (!hci_can_send_command_packet_now()) { return; }
    if (s_pub_addr_state == 1) {
        uint8_t target[6];
        bool all_zero = true;
        for (int i = 0; i < 6; i++) {
            if (s_pub_addr[i] != 0) { all_zero = false; break; }
        }
        if (all_zero && s_have_factory_bd_addr) {
            memcpy(target, s_factory_bd_addr, 6);
        } else {
            memcpy(target, s_pub_addr, 6);
        }
        s_pub_addr_state = 2;
        s_pub_addr_ts_ms = now;
        hci_send_cmd(&s_hci_write_bd_addr, target);
    } else if (s_pub_addr_state == 3) {
        s_pub_addr_state = 4;
        s_pub_addr_ts_ms = now;
        hci_send_cmd(&hci_read_bd_addr);
    }
}
#endif

static void hci_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    if (type != HCI_EVENT_PACKET || size < 3) { return; }
    uint8_t ev = hci_event_packet_get_type(packet);
    if (ev == HCI_EVENT_COMMAND_COMPLETE && size >= 6) {
        uint16_t op = little_endian_read_16(packet, 3);
        uint8_t st = packet[5];
        if (op == HCI_OPCODE_HCI_LE_SET_ADVERTISING_ENABLE) {
            if (st != ERROR_CODE_SUCCESS) {
                if (s_adv_want_on) {
                    printf("bt: adv enable failed status=0x%02x; will retry\n", (unsigned)st);
                    s_adv_on = 0;
                    uint16_t delay = s_adv_retry_backoff_ms
                                     ? (uint16_t)(s_adv_retry_backoff_ms * 2u)
                                     : ADV_RETRY_MIN_MS;
                    if (delay > ADV_RETRY_MAX_MS) { delay = ADV_RETRY_MAX_MS; }
                    s_adv_retry_backoff_ms = delay;
                    s_adv_retry_at_ms = periph_now_ms() + delay;
                    if (s_adv_retry_at_ms == 0) { s_adv_retry_at_ms = 1u; }
                    notify_state_if_changed();
                }
            } else {
                s_adv_retry_at_ms = 0;
                s_adv_retry_backoff_ms = 0;
                if (s_adv_want_on && !s_adv_on) {
                    s_adv_on = 1;
                    notify_state_if_changed();
                }
            }
            return;
        }
#if PERIPH_HAVE_PUB_ADDR_HCI
        if (s_pub_addr_state != 0) {
            if (s_pub_addr_state == 2 && op == HCI_OPCODE_WRITE_BD_ADDR_VENDOR) {
                if (st != ERROR_CODE_SUCCESS) {
                    printf("bt: Write BD_ADDR (0xFC01) failed status=0x%02x\n", (unsigned)st);
                    s_pub_addr_state = 0;
                    reconcile_adv(true);
                } else {
                    s_pub_addr_state = 3;
                    s_pub_addr_ts_ms = periph_now_ms();
                    pump_pub_addr();
                }
                return;
            }
            if (s_pub_addr_state == 4 && op == HCI_OPCODE_HCI_READ_BD_ADDR) {
                bd_addr_t cur;
                gap_local_bd_addr(cur);
                printf("bt: public BD_ADDR active: %s\n", bd_addr_to_str(cur));
                s_pub_addr_state = 0;
                reconcile_adv(true);
                return;
            }
        }
#endif
    }
#if PERIPH_HAVE_PUB_ADDR_HCI
    if (ev == HCI_EVENT_TRANSPORT_PACKET_SENT && (s_pub_addr_state == 1 || s_pub_addr_state == 3)) {
        pump_pub_addr();
        return;
    }
#endif
    if (ev == HCI_EVENT_LE_META &&
        hci_event_le_meta_get_subevent_code(packet) == HCI_SUBEVENT_LE_ADVERTISING_SET_TERMINATED) {
        s_adv_on = 0;
        reconcile_adv(true);
        return;
    }
    if (ev == HCI_EVENT_META_GAP &&
        hci_event_gap_meta_get_subevent_code(packet) == GAP_SUBEVENT_LE_CONNECTION_COMPLETE &&
        gap_subevent_le_connection_complete_get_status(packet) != ERROR_CODE_SUCCESS &&
        gap_subevent_le_connection_complete_get_role(packet) != 0) {
        if (s_cur_type == 0x00) { s_adv_on = 0; }
        reconcile_adv(true);
        return;
    }
    if (ev != BTSTACK_EVENT_STATE) { return; }
    if (btstack_event_state_get_state(packet) == HCI_STATE_WORKING) {
        s_hci_up = 1;
#if PERIPH_HAVE_PUB_ADDR_HCI
        if (!s_have_factory_bd_addr) {
            gap_local_bd_addr(s_factory_bd_addr);
            s_have_factory_bd_addr = true;
        }
        if (s_pub_addr_state != 0) {
            pump_pub_addr();
            return;
        }
#endif
        reconcile_adv(true);
    } else {
        bool was_up = (s_hci_up != 0);
        s_hci_up = 0;
        s_adv_on = 0;
        s_adv_want_on = false;
        s_adv_retry_at_ms = 0;
        s_adv_retry_backoff_ms = 0;
#if PERIPH_HAVE_PUB_ADDR_HCI
        s_pub_addr_state = 0;
#endif
        if (was_up) {
            s_periph_links = 0;
            gatt_server_reset_all_links();
#ifndef BTGW_PERIPH_HOST_TEST
            for (size_t i = 0; i < bt_registry_count(); i++) {
                bt_device_t *d = bt_registry_at(i);
                if (d && d->connected) {
                    d->connected = false;
                    d->role = 0;
                    d->con_handle = 0;
                }
            }
#endif
            notify_state_if_changed();
        }
    }
}

void bt_peripheral_init(const char *name) {
    memset(s_adv_svcs, 0, sizeof s_adv_svcs);
    s_adv_owner       = NULL;
    s_int_owner       = NULL;
    s_int_min_units   = 0;
    s_int_max_units   = 0;
    s_user_start      = 0;
    s_user_hold       = 0;
    s_have_custom     = 0;
    s_custom_flags    = BT_ADV_F_CONNECTABLE | BT_ADV_F_AUTO_RESTART;
    s_beacon_active   = false;
    s_adv_on          = 0;
    s_adv_want_on     = false;
    s_adv_retry_at_ms = 0;
    s_adv_retry_backoff_ms = 0;
    s_periph_links    = 0;
    s_bd_addr_owner   = NULL;
    s_bd_addr_modified = false;
    s_rand_addr_active = false;
    s_disc_mode       = BT_DISC_RECENT_BOOT;
    s_boot_timeout_s  = BT_BOOT_TIMEOUT_DEF_S;
    arm_boot_timer(periph_now_ms());
    s_default_adv_ms  = BT_ADV_INT_DEF_MS;
    s_rot_idx         = 0;
    s_rot_ms          = 0;
    s_last_state_flags = -1;
    s_last_state_mode  = BT_DISC_RECENT_BOOT;
    snprintf(s_name, sizeof s_name, "%s", name && *name ? name : "btgw");
    gap_set_max_number_peripheral_connections(CONFIG_BT_MAX_LINKS);
    s_hci.callback = &hci_handler;
    hci_add_event_handler(&s_hci);
    printf("bt: peripheral ready (discovery policy: recent_boot, %lus)\n",
           (unsigned long)s_boot_timeout_s);
}

void bt_peripheral_tick(void) {
    if (!s_hci_up) { return; }
#if PERIPH_HAVE_PUB_ADDR_HCI
    if (s_pub_addr_state != 0) {
        pump_pub_addr();
        return;
    }
#endif
    uint32_t now = periph_now_ms();
    if (s_adv_retry_at_ms != 0) {
        if ((int32_t)(now - s_adv_retry_at_ms) < 0) {
            return;
        }
        s_adv_retry_at_ms = 0;
        reconcile_adv(true);
        return;
    }

    /* Rotate Layer-3 ScanRsp when multiple 128-bit advertised UUIDs are active. */
    if (!s_beacon_active && !s_user_start && policy_allows_layer3(now)) {
        const uint8_t *u128s[ADV_SVC_MAX + 2];
        if (collect_u128_list(u128s) > 1) {
            if (!s_rot_ms) { s_rot_ms = now; }
            else if ((uint32_t)(now - s_rot_ms) >= ADV_ROTATE_MS) {
                s_rot_idx++;
                s_rot_ms = now;
            }
        }
    }
    reconcile_adv(false);
}

void bt_adv_set_disc_mode(bt_disc_mode_t mode) {
    s_disc_mode = mode;
    s_user_hold = 0;
    if (mode == BT_DISC_RECENT_BOOT) {
        arm_boot_timer(periph_now_ms());
    }
    if (mode == BT_DISC_NEVER) {
        s_user_start = 0;
        s_adv_owner  = NULL;
    }
    reconcile_adv(false);
}

bt_disc_mode_t bt_adv_get_disc_mode(void) { return s_disc_mode; }

void bt_adv_set_boot_timeout_s(uint32_t seconds) {
    if (seconds < BT_BOOT_TIMEOUT_MIN_S) { seconds = BT_BOOT_TIMEOUT_MIN_S; }
    if (seconds > BT_BOOT_TIMEOUT_MAX_S) { seconds = BT_BOOT_TIMEOUT_MAX_S; }
    s_boot_timeout_s = seconds;
    if (s_disc_mode == BT_DISC_RECENT_BOOT) {
        arm_boot_timer(periph_now_ms());
        reconcile_adv(false);
    }
}

uint32_t bt_adv_get_boot_timeout_s(void) { return s_boot_timeout_s; }

uint32_t bt_adv_boot_remaining_s(void) {
    if (s_disc_mode != BT_DISC_RECENT_BOOT) { return 0; }
    uint32_t now = periph_now_ms();
    if (!s_boot_armed) { return s_boot_timeout_s; }
    if (s_periph_links > 0) { return s_boot_timeout_s; }
    int32_t rem = (int32_t)(s_boot_deadline_ms - now);
    if (rem <= 0) { return 0; }
    return (uint32_t)((rem + 999) / 1000);
}

void bt_adv_set_default_interval_ms(uint16_t ms) {
    if (ms < BT_ADV_INT_MIN_MS) { ms = BT_ADV_INT_MIN_MS; }
    if (ms > BT_ADV_INT_MAX_MS) { ms = BT_ADV_INT_MAX_MS; }
    s_default_adv_ms = ms;
    reconcile_adv(false);
}

uint16_t bt_adv_get_default_interval_ms(void) { return s_default_adv_ms; }

void bt_adv_set_discoverable(bool on) {
    bt_adv_set_disc_mode(on ? BT_DISC_ALWAYS : BT_DISC_NEVER);
}

bool bt_adv_is_discoverable(void) { return s_disc_mode != BT_DISC_NEVER; }
bool bt_adv_is_active(void)       { return s_adv_on != 0; }
bool bt_adv_policy_active(void)   { return !s_user_hold && policy_allows_layer3(periph_now_ms()); }
void bt_adv_refresh(void)         { reconcile_adv(false); }

int bt_periph_state_flags(void) {
    int f = (int)BT_PERIPH_ST_SUPPORTED;
    if (bt_adv_policy_active())     { f |= (int)BT_PERIPH_ST_ENABLED; }
    if (bt_adv_is_active())         { f |= (int)BT_PERIPH_ST_ADV; }
    if (gatt_server_smp_enabled())  { f |= (int)BT_PERIPH_ST_SMP; }
    return f;
}

void bt_periph_set_state_cb(bt_periph_state_cb_t cb) {
    s_state_cb = cb;
    s_last_state_flags = bt_periph_state_flags();
    s_last_state_mode  = s_disc_mode;
}

void bt_adv_on_periph_connect(void) {
    s_periph_links++;
    /* Controller automatically stopped connectable ADV_IND when peer connected. */
    if (s_cur_type == 0x00) { s_adv_on = 0; }
    if (s_disc_mode == BT_DISC_RECENT_BOOT) {
        arm_boot_timer(periph_now_ms());
    }
    if (s_user_start && !(s_custom_flags & BT_ADV_F_AUTO_RESTART)) {
        /* One-shot connectable adv: do not auto-restart until disconnect or explicit start. */
        disable_adv_now();
        notify_state_if_changed();
        return;
    }
    reconcile_adv(true);
}

int bt_adv_periph_link_count(void) {
    return s_periph_links;
}

void bt_adv_on_periph_disconnect(void) {
    if (s_periph_links > 0) { s_periph_links--; }
    if (s_disc_mode == BT_DISC_RECENT_BOOT) {
        /* Restart full boot BLE-on countdown whenever a client disconnects. */
        arm_boot_timer(periph_now_ms());
    }
    if (s_user_start && !(s_custom_flags & BT_ADV_F_AUTO_RESTART)) {
        return;
    }
    reconcile_adv(true);
}

int bt_adv_data_owner(void *owner, const uint8_t *adv, uint16_t adv_len,
                      const uint8_t *scan_rsp, uint16_t scan_len) {
    if (adv_len > 31 || scan_len > 31) { return -1; }
    if ((adv_len && !adv) || (scan_len && !scan_rsp)) { return -1; }
    if (s_adv_owner && s_adv_owner != owner && s_user_start) { return -16; /* PEX_EBUSY */ }
    if (adv_len)  { memcpy(s_custom_adv, adv, adv_len); }
    if (scan_len) { memcpy(s_custom_scan, scan_rsp, scan_len); }
    s_custom_adv_len  = (uint8_t)adv_len;
    s_custom_scan_len = (uint8_t)scan_len;
    s_have_custom     = 1;
    s_adv_owner       = owner;
    if (owner && !s_bd_addr_owner && (s_bd_addr_modified || s_rand_addr_active)) {
        s_bd_addr_owner = owner;
    }
    if (s_user_start) { reconcile_adv(false); }
    return 0;
}

int bt_adv_config_owner(void *owner, uint32_t flags) {
    if (s_adv_owner && s_adv_owner != owner && s_user_start) { return -16; /* PEX_EBUSY */ }
    s_custom_flags = flags;
    s_adv_owner    = owner;
    if (s_user_start) { reconcile_adv(false); }
    return 0;
}

int bt_adv_start_owner(void *owner, uint16_t interval_min, uint16_t interval_max) {
    if (s_adv_owner && s_adv_owner != owner && s_user_start) { return -16; /* PEX_EBUSY */ }
    if (interval_min && (interval_min < ADV_INT_LO || interval_min > ADV_INT_HI)) { return -1; }
    if (interval_max && (interval_max < ADV_INT_LO || interval_max > ADV_INT_HI)) { return -1; }
    if (interval_min && interval_max && interval_min > interval_max) { return -1; }
    s_custom_imin = interval_min;
    s_custom_imax = interval_max ? interval_max : interval_min;
    s_adv_owner   = owner;
    if (owner && !s_bd_addr_owner && (s_bd_addr_modified || s_rand_addr_active)) {
        s_bd_addr_owner = owner;
    }
    s_user_hold   = 0;
    s_user_start  = 1;
    reconcile_adv(true);
    return 0;
}

int bt_adv_stop_owner(void *owner) {
    if (s_user_start && s_adv_owner && owner && s_adv_owner != owner) { return -16; }
    s_user_start = 0;
    s_adv_owner  = NULL;
    if (!owner) { s_user_hold = 1; }
    reconcile_adv(false);
    return 0;
}

int bt_adv_set_interval_owner(void *owner, uint16_t min_ms, uint16_t max_ms) {
    if (min_ms == 0 && max_ms == 0) {
        if (!owner || s_int_owner == owner) {
            s_int_owner     = NULL;
            s_int_min_units = 0;
            s_int_max_units = 0;
            reconcile_adv(false);
        }
        return 0;
    }
    if (min_ms < BT_ADV_INT_MIN_MS || min_ms > BT_ADV_INT_MAX_MS) { return -1; }
    if (max_ms == 0) { max_ms = min_ms; }
    if (max_ms < min_ms || max_ms > BT_ADV_INT_MAX_MS) { return -1; }
    s_int_owner     = owner;
    s_int_min_units = ms_to_adv_units(min_ms);
    s_int_max_units = ms_to_adv_units(max_ms);
    reconcile_adv(false);
    return 0;
}

int bt_adv_service_set(void *owner, const char *uuid, bool enable) {
    bool is_128 = false;
    uint16_t u16 = 0;
    uint8_t u128[16];
    if (!parse_uuid_le(uuid, &is_128, &u16, u128)) { return -1; }

    /* Find existing entry for (owner, uuid). */
    int found = -1, free_i = -1;
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (s_adv_svcs[i].used) {
            if (s_adv_svcs[i].owner == owner && s_adv_svcs[i].is_128 == is_128 &&
                (is_128 ? memcmp(s_adv_svcs[i].u128, u128, 16) == 0 : s_adv_svcs[i].u16 == u16)) {
                found = i;
                break;
            }
        } else if (free_i < 0) {
            free_i = i;
        }
    }

    if (!enable) {
        if (found >= 0) {
            memset(&s_adv_svcs[found], 0, sizeof s_adv_svcs[found]);
            reconcile_adv(false);
        }
        return 0;
    }
    if (found >= 0) { return 0; }
    if (free_i < 0) { return -2; /* PEX_ENOMEM */ }
    s_adv_svcs[free_i].used   = true;
    s_adv_svcs[free_i].owner  = owner;
    s_adv_svcs[free_i].is_128 = is_128;
    s_adv_svcs[free_i].u16    = u16;
    if (is_128) { memcpy(s_adv_svcs[free_i].u128, u128, 16); }
    reconcile_adv(false);
    return 0;
}

int bt_adv_beacon(const uint8_t *data, uint16_t len, uint32_t duration_ms, uint16_t interval_ms) {
    if (len > 31 || (len && !data)) { return -1; }
    if (duration_ms < 20u || duration_ms > 10000u) { return -1; }
    if (interval_ms == 0) { interval_ms = 20u; }
    if (interval_ms < 20u || interval_ms > 1000u) { return -1; }

    if (len) { memcpy(s_beacon_data, data, len); }
    s_beacon_len    = (uint8_t)len;
    s_beacon_units  = ms_to_adv_units(interval_ms);
    s_beacon_end_ms = periph_now_ms() + duration_ms;
    s_beacon_active = true;
    reconcile_adv(true);
    return 0;
}

void bt_adv_unload(void *owner) {
    if (!owner) { return; }
    bool changed = false;
    bool was_adv_owner = (s_adv_owner == owner);
    for (int i = 0; i < ADV_SVC_MAX; i++) {
        if (s_adv_svcs[i].used && s_adv_svcs[i].owner == owner) {
            memset(&s_adv_svcs[i], 0, sizeof s_adv_svcs[i]);
            changed = true;
        }
    }
    if (s_int_owner == owner) {
        s_int_owner     = NULL;
        s_int_min_units = 0;
        s_int_max_units = 0;
        changed = true;
    }
    if (was_adv_owner) {
        s_user_start   = 0;
        s_have_custom  = 0;
        s_adv_owner    = NULL;
        s_custom_flags = BT_ADV_F_CONNECTABLE | BT_ADV_F_AUTO_RESTART;
        changed = true;
    }
    if (s_bd_addr_owner == owner || (!s_bd_addr_owner && was_adv_owner)) {
        if (s_bd_addr_modified) {
            static const uint8_t zero_addr[6] = { 0 };
            s_bd_addr_owner = NULL;
            s_bd_addr_modified = false;
            (void)bt_adv_set_public_addr_owner(NULL, zero_addr);
            changed = true;
        } else if (s_rand_addr_active) {
            s_bd_addr_owner = NULL;
            s_rand_addr_active = false;
#if PERIPH_HAVE_PUB_ADDR_HCI
            if (s_adv_on) { disable_adv_now(); }
            gap_random_address_set_mode(GAP_RANDOM_ADDRESS_TYPE_OFF);
#endif
            changed = true;
        }
    }
    if (changed) { reconcile_adv(false); }
}

int bt_adv_data(const uint8_t *adv, uint16_t adv_len, const uint8_t *scan_rsp, uint16_t scan_len) {
    return bt_adv_data_owner(NULL, adv, adv_len, scan_rsp, scan_len);
}

int bt_adv_start(uint16_t interval_min, uint16_t interval_max) {
    return bt_adv_start_owner(NULL, interval_min, interval_max);
}

void bt_adv_stop(void) {
    (void)bt_adv_stop_owner(NULL);
}

int bt_adv_set_addr_owner(void *owner, const uint8_t addr[6]) {
    if (!addr) { return -1; }
#if PERIPH_HAVE_PUB_ADDR_HCI
    s_pub_addr_state = 0;
#endif
    bool was_on = (s_adv_on != 0);
    if (was_on) { disable_adv_now(); }
    gap_random_address_set(addr);
    s_rand_addr_active = true;
    s_bd_addr_modified = false;
    s_bd_addr_owner = owner;
    if (was_on) { reconcile_adv(true); }
    return 0;
}

int bt_adv_set_public_addr_owner(void *owner, const uint8_t addr[6]) {
    if (!addr) { return -1; }
    bool all_zero = true;
    for (int i = 0; i < 6; i++) {
        if (addr[i] != 0) { all_zero = false; break; }
    }
    s_rand_addr_active = false;
    if (all_zero) {
        s_bd_addr_modified = false;
        s_bd_addr_owner = NULL;
    } else {
        s_bd_addr_modified = true;
        s_bd_addr_owner = owner;
    }
#if PERIPH_HAVE_PUB_ADDR_HCI
    memcpy(s_pub_addr, addr, 6);
    if (s_adv_on) { disable_adv_now(); }
    gap_random_address_set_mode(GAP_RANDOM_ADDRESS_TYPE_OFF);
    s_pub_addr_state = 1;
    s_pub_addr_ts_ms = periph_now_ms();
    pump_pub_addr();
#endif
    return 0;
}

int bt_adv_set_addr(const uint8_t addr[6]) {
    return bt_adv_set_addr_owner(s_adv_owner, addr);
}

int bt_adv_set_public_addr(const uint8_t addr[6]) {
    return bt_adv_set_public_addr_owner(s_adv_owner, addr);
}
