/*
 * Bluetooth bring-up and the transport-neutral half of the stack.
 *
 * Deliberately says nothing about LE: the device registry is keyed by
 * (transport, address) so Classic can be added later without reshaping the
 * data model, the JSON schema or the Lua API. Only src/bt/le/ knows about GATT.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "autoconf.h"
#include "btstack.h"
#if CONFIG_RADIO_CYW43
#include "pico/cyw43_arch.h"
#endif
#if CONFIG_RADIO_ESP_C6
#include "net/esp_c6_spi.h"
#endif

#include "bt/bt.h"
#include "api/ops.h"
#include "api/api.h"
#include "bt/registry.h"
#include "bt/le/central.h"
#include "bt/le/gattdb.h"
#include "bt/le/bond.h"
#include "config/config.h"
#include "autoconf.h"
#if CONFIG_PEX && CONFIG_BT_LE
#include "pex/pex_scan_sched.h"
#endif
#if CONFIG_NET_WIFI
#include "net/wifi.h"   /* wifi_bt_hold(): keep the BT controller off the bus during WiFi's boot join */
#endif
#include "bt/le/gattserver.h"
#include "net/peer_fwd.h"
#include "net/ws.h"
#include "autoconf.h"
#if CONFIG_BT_CLASSIC
#include "bt/classic/spp.h"
#endif
#if CONFIG_BT_CLASSIC_NAP
#include "bt/classic/nap.h"
#endif
#if CONFIG_BT_PERIPHERAL
#include "bt/le/peripheral.h"
#endif

static btstack_packet_callback_registration_t hci_cb;
static bool s_ready;
/* Whether bt_init() ran, i.e. whether BTstack exists at all.
 *
 * NOT the same as s_ready, which means the controller reached HCI_STATE_WORKING.
 * main() calls bt_init() only when cyw43_arch_init() SUCCEEDS, but the main
 * loop calls bt_power_on_tick() and le_central_tick() unconditionally. On a
 * boot where the radio fails to come up ("cyw43: init failed"), BTstack is
 * never initialised, so btstack_run_loop's `the_run_loop` is still NULL --
 * and every btstack_run_loop_* entry point is a thunk that dereferences it:
 *
 *     ldr r3, [the_run_loop]   ; NULL
 *     ldr r3, [r3, #28]        ; reads boot ROM 0x0000001C
 *     blx r3                   ; = 0x30322029 -> unmapped -> BusFault
 *
 * That is the whole of the "intermittent HardFault" (task #42): a NULL-vtable
 * call that lands on a boot-ROM constant, which is why the faulting address
 * was byte-identical on every occurrence. */
static bool s_stack_up;

/* --- unhandled-event tracing ----------------------------------------------
 * A generic Bluetooth tool should not silently discard what the stack tells
 * it. Anything this firmware does not explicitly act on is surfaced as a
 * bt.unhandled event, which is how you find out that a peripheral is doing
 * something we have no code for yet -- rather than wondering why nothing
 * happened.
 *
 * On by default; bt.trace turns it off. The only high-rate event is the
 * advertising report, which IS handled, so this stays quiet in normal use. */
static bool s_trace_unhandled = true;
static bool s_link_log = true;
static uint32_t s_unhandled_count;
uint32_t bt_unhandled_count(void) { return s_unhandled_count; }

const char *bt_hci_reason(uint8_t status) {
    switch (status) {
        case 0x00: return "ok";
        case 0x04: return "page timeout";
        case 0x05: return "authentication failed";
        case 0x06: return "pin or key missing";
        case 0x08: return "connection timeout";
        case 0x0b: return "acl already exists";
        case 0x0d: return "rejected, limited resources";
        case 0x0e: return "rejected, security";
        case 0x13: return "remote ended";
        case 0x14: return "remote ended, resources";
        case 0x15: return "remote ended, power off";
        case 0x16: return "local ended";
        case 0x18: return "pairing not allowed";
        case 0x22: return "lmp response timeout";
        case 0x3e: return "connection failed to establish";
        default:   return "error";
    }
}

void bt_log(const char *level, const char *fmt, ...) {
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    printf("bt: %s\n", msg);
    if (!s_link_log) { return; }
    if (!level || (strcmp(level, "warn") != 0 && strcmp(level, "error") != 0)) {
        level = "info";
    }
    char esc[320];
    api_json_escape(esc, sizeof esc, msg);
    char json[400];
    snprintf(json, sizeof json,
             "{\"src\":\"bt\",\"level\":\"%s\",\"message\":\"%s\"}", level, esc);
    api_emit("log", json);
}

/* Events some part of this firmware acts on. Listed explicitly rather than
 * inferred, so adding a handler without adding it here shows up as noise and
 * gets noticed. */
static bool event_is_handled(uint8_t evt) {
    switch (evt) {
        case BTSTACK_EVENT_STATE:
        case HCI_EVENT_DISCONNECTION_COMPLETE:
        case HCI_EVENT_META_GAP:
        case GAP_EVENT_ADVERTISING_REPORT:
        /* BTstack delivers LE events twice: the raw HCI_EVENT_LE_META (0x3e)
         * and a cooked GAP_/GATT_ event. We act on the cooked form, so the raw
         * one is not "unhandled" -- and counting it as such buried the trace
         * under one entry per advertisement, which is exactly the noise that
         * makes a diagnostic useless. */
        case HCI_EVENT_LE_META:
        case HCI_EVENT_TRANSPORT_PACKET_SENT:
        case HCI_EVENT_COMMAND_COMPLETE:
        case HCI_EVENT_COMMAND_STATUS:
        case HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS:
        case BTSTACK_EVENT_NR_CONNECTIONS_CHANGED:
        case HCI_EVENT_VENDOR_SPECIFIC:
        case SM_EVENT_JUST_WORKS_REQUEST:
        case SM_EVENT_PASSKEY_INPUT_NUMBER:
        case SM_EVENT_NUMERIC_COMPARISON_REQUEST:
        case SM_EVENT_PAIRING_COMPLETE:
        case GATT_EVENT_SERVICE_QUERY_RESULT:
        case GATT_EVENT_CHARACTERISTIC_QUERY_RESULT:
        case GATT_EVENT_ALL_CHARACTERISTIC_DESCRIPTORS_QUERY_RESULT:
        case GATT_EVENT_QUERY_COMPLETE:
        case GATT_EVENT_NOTIFICATION:
        case GATT_EVENT_INDICATION:
        case GATT_EVENT_CHARACTERISTIC_VALUE_QUERY_RESULT:
        case GATT_EVENT_MTU:
        case ATT_EVENT_MTU_EXCHANGE_COMPLETE:
        case ATT_EVENT_CAN_SEND_NOW:
        case ATT_EVENT_HANDLE_VALUE_INDICATION_COMPLETE:
        case L2CAP_EVENT_CAN_SEND_NOW:
        case HCI_EVENT_INQUIRY_COMPLETE:
        case HCI_EVENT_INQUIRY_RESULT:
        case HCI_EVENT_INQUIRY_RESULT_WITH_RSSI:
        case HCI_EVENT_CONNECTION_COMPLETE:
        case HCI_EVENT_PIN_CODE_REQUEST:
        case HCI_EVENT_LINK_KEY_REQUEST:
        case HCI_EVENT_LINK_KEY_NOTIFICATION:
        case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        case HCI_EVENT_AUTHENTICATION_COMPLETE:
        case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE:
        case HCI_EVENT_ROLE_CHANGE:
        case HCI_EVENT_MODE_CHANGE:
        case GAP_EVENT_INQUIRY_RESULT:
        case GAP_EVENT_INQUIRY_COMPLETE:
        case RFCOMM_EVENT_CHANNEL_OPENED:
        case RFCOMM_EVENT_CHANNEL_CLOSED:
        case RFCOMM_EVENT_INCOMING_CONNECTION:
        case RFCOMM_EVENT_CAN_SEND_NOW:
        case RFCOMM_EVENT_REMOTE_MODEM_STATUS:
        case SDP_EVENT_QUERY_COMPLETE:
        case SDP_EVENT_QUERY_RFCOMM_SERVICE:
        case BNEP_EVENT_SERVICE_REGISTERED:
        case BNEP_EVENT_CHANNEL_OPENED:
        case BNEP_EVENT_CHANNEL_CLOSED:
        case BNEP_EVENT_CHANNEL_TIMEOUT:
        case BNEP_EVENT_CAN_SEND_NOW:
            return true;
        default:
            return false;
    }
}

/* Names for the ones worth recognising at a glance; everything else is
 * reported by code, which is still enough to look up. */
static const char *event_name(uint8_t evt) {
    switch (evt) {
        case HCI_EVENT_CONNECTION_COMPLETE:            return "connection_complete";
        case HCI_EVENT_CONNECTION_REQUEST:             return "connection_request";
        case HCI_EVENT_ENCRYPTION_CHANGE:              return "encryption_change";
        case HCI_EVENT_ENCRYPTION_KEY_REFRESH_COMPLETE:return "encryption_key_refresh";
        case HCI_EVENT_READ_REMOTE_VERSION_INFORMATION_COMPLETE: return "remote_version";
        case HCI_EVENT_INQUIRY_COMPLETE:               return "inquiry_complete";
        case HCI_EVENT_INQUIRY_RESULT:                 return "inquiry_result";
        case SM_EVENT_IDENTITY_RESOLVING_STARTED:      return "sm_irk_resolving_started";
        case SM_EVENT_IDENTITY_RESOLVING_SUCCEEDED:    return "sm_irk_resolved";
        case SM_EVENT_IDENTITY_RESOLVING_FAILED:       return "sm_irk_unresolved";
        case SM_EVENT_REENCRYPTION_STARTED:            return "sm_reencryption_started";
        case SM_EVENT_REENCRYPTION_COMPLETE:           return "sm_reencryption_complete";
        case SM_EVENT_AUTHORIZATION_REQUEST:           return "sm_authorization_request";
        case ATT_EVENT_CONNECTED:                      return "att_connected";
        case ATT_EVENT_DISCONNECTED:                   return "att_disconnected";
        case L2CAP_EVENT_CONNECTION_PARAMETER_UPDATE_RESPONSE: return "l2cap_conn_param_response";
        case GAP_EVENT_INQUIRY_RESULT:                 return "gap_inquiry_result";
        default:                                       return "unknown";
    }
}

static void trace_unhandled(uint8_t evt, const uint8_t *pkt, uint16_t size) {
    s_unhandled_count++;
    if (!s_trace_unhandled) {
        return;
    }
    char hex[2 * 24 + 1];
    uint16_t n = size > 24 ? 24 : size;   /* a prefix is enough to identify it */
    for (uint16_t i = 0; i < n; i++) {
        snprintf(hex + i * 2, 3, "%02x", pkt[i]);
    }
    hex[n * 2] = 0;
    char json[200];
    snprintf(json, sizeof(json),
             "{\"code\":\"0x%02x\",\"name\":\"%s\",\"len\":%u,\"hex\":\"%s\"%s}",
             evt, event_name(evt), size, hex, size > 24 ? ",\"truncated\":true" : "");
    api_emit("bt.unhandled", json);
}

bool bt_ready(void) { return s_ready; }
bool bt_stack_up(void) { return s_stack_up; }

bool bt_radio_busy(void) {
#if CONFIG_BT_CLASSIC
    if (classic_radio_busy()) { return true; }
#endif
    return le_radio_busy();
}

static void hci_handler(uint8_t type, uint16_t ch, uint8_t *pkt, uint16_t size) {
    (void)ch;
    if (type != HCI_EVENT_PACKET) {
        return;
    }
    switch (hci_event_packet_get_type(pkt)) {
        case BTSTACK_EVENT_STATE:
            s_ready = (btstack_event_state_get_state(pkt) == HCI_STATE_WORKING);
            if (s_ready) {
                bd_addr_t addr;
                gap_local_bd_addr(addr);
                printf("bt: up, local address %s\n", bd_addr_to_str(addr));
            } else {
                printf("bt: state %u\n", btstack_event_state_get_state(pkt));
            }
            break;
        case HCI_EVENT_META_GAP:
            if (hci_event_gap_meta_get_subevent_code(pkt) == GAP_SUBEVENT_LE_CONNECTION_COMPLETE) {
                bd_addr_t peer;
                gap_subevent_le_connection_complete_get_peer_address(pkt, peer);
                uint8_t st = gap_subevent_le_connection_complete_get_status(pkt);
                if (st != ERROR_CODE_SUCCESS) {
#if CONFIG_BT_PERIPHERAL
                    if (gap_subevent_le_connection_complete_get_role(pkt) != 0) {
                        printf("bt: incoming %s connection failed (hci 0x%02x)\n",
                               bd_addr_to_str(peer), st);
                        bt_adv_refresh();
                        break;
                    }
#endif
                    /* A connect that did not happen -- cancelled after its
                     * timeout (0x02), or never established (0x3E). Taking it
                     * for a connection left a phantom link: the device stayed
                     * "connected" on a dead handle and no later connect to it
                     * was ever tried. */
                    le_on_connect_failed(st, peer);
                    break;
                }
                printf("bt: %s link: interval %u x 1.25 ms, latency %u, timeout %u0 ms\n", bd_addr_to_str(peer),
                       gap_subevent_le_connection_complete_get_conn_interval(pkt),
                       gap_subevent_le_connection_complete_get_conn_latency(pkt),
                       gap_subevent_le_connection_complete_get_supervision_timeout(pkt));
#if CONFIG_BT_PERIPHERAL
                /* Role 0 is central. A phone that connected to our advert
                 * is not one of the central's outgoing links; handing it to
                 * le_on_connected would start a client discovery and, with
                 * no free slot, disconnect the phone. */
                if (gap_subevent_le_connection_complete_get_role(pkt) != 0) {
                    le_on_incoming(gap_subevent_le_connection_complete_get_connection_handle(pkt),
                                   peer,
                                   gap_subevent_le_connection_complete_get_peer_address_type(pkt));
                    break;
                }
#endif
                le_on_connected(gap_subevent_le_connection_complete_get_connection_handle(pkt),
                                peer,
                                gap_subevent_le_connection_complete_get_peer_address_type(pkt));
            }
            break;
        case HCI_EVENT_LE_META:
            /* A peer (or this side) changed the link's parameters: log what
             * the link now runs at, so a drop can be read against them. */
            if (hci_event_le_meta_get_subevent_code(pkt) == HCI_SUBEVENT_LE_CONNECTION_UPDATE_COMPLETE) {
                hci_con_handle_t h = hci_subevent_le_connection_update_complete_get_connection_handle(pkt);
                bt_device_t *d = bt_registry_by_handle(h);
                char json[160];
                snprintf(json, sizeof json,
                         "{\"addr\":\"%s\",\"status\":%u,\"interval_x1250us\":%u,\"latency\":%u,\"timeout_ms\":%u}",
                         d ? bd_addr_to_str(d->addr) : "?",
                         hci_subevent_le_connection_update_complete_get_status(pkt),
                         hci_subevent_le_connection_update_complete_get_conn_interval(pkt),
                         hci_subevent_le_connection_update_complete_get_conn_latency(pkt),
                         10u * hci_subevent_le_connection_update_complete_get_supervision_timeout(pkt));
                printf("bt: link update %s\n", json);
                api_emit("dev.link_params", json);
            }
            break;
        case HCI_EVENT_DISCONNECTION_COMPLETE:
            le_on_disconnected(hci_event_disconnection_complete_get_connection_handle(pkt),
                               hci_event_disconnection_complete_get_reason(pkt));
            break;
        default:
            /* Not acted on anywhere in this firmware -- say so rather than
             * dropping it silently. */
            if (!event_is_handled(hci_event_packet_get_type(pkt))) {
                trace_unhandled(hci_event_packet_get_type(pkt), pkt, size);
            }
            break;
    }
}

/* --- ATT MTU ----------------------------------------------------------------
 * The MTU a connection asks for. BTstack exchanges it once, automatically,
 * as each connection comes up, offering l2cap_max_le_mtu() -- and the spec
 * allows one exchange per connection, so a new value applies to the NEXT
 * connection, not to one already up.
 *
 * The ceiling is l2cap_max_mtu(): HCI_ACL_PAYLOAD_SIZE less the L2CAP
 * header, 255 on this LE-only build (include/btstack_config.h). Lowering is
 * immediate (l2cap_set_max_le_mtu). Raising back to the ceiling is not:
 * BTstack takes a value only BELOW the ceiling and never clears the override
 * it set, so that case is saved and applies from the next boot -- the reply
 * says so ("reboot_needed") rather than claiming a change it did not make.
 *
 * Kept in cfg/bt.json as {"max_mtu": n} and applied in bt_init(), alongside
 * the pairing settings ("io_capability", "mitm"; see bond.c). The file is
 * always written whole from the current state, so saving one never drops
 * another. */
#define BT_CFG_PATH "cfg/bt.json"
#define MTU_MIN 23
static uint16_t s_mtu_saved;           /* 0 = never set: BTstack's own default */
static bool s_cfg_dirty;               /* flushed from main loop in bt_power_on_tick() */
#if CONFIG_BT_CLASSIC && !CONFIG_BT_CLASSIC_NAP
static bool s_classic_discoverable;    /* Classic GAP discoverable when NAP is not built */
#endif

#if CONFIG_BT_CLASSIC
static bool classic_discoverable_get(void) {
#if CONFIG_BT_CLASSIC_NAP
    return nap_discoverable_get();
#else
    return s_classic_discoverable;
#endif
}

static void classic_discoverable_set(bool on) {
#if CONFIG_BT_CLASSIC_NAP
    nap_discoverable_set(on);
#else
    if (s_classic_discoverable == on) { return; }
    s_classic_discoverable = on;
    gap_discoverable_control(on ? 1 : 0);
    bt_log("info", "classic discoverable %s", on ? "on" : "off");
    s_cfg_dirty = true;
#endif
}
#endif

static bool cfg_save(void) {
    char j[512];
    le_scan_rate_t sr;
    le_scan_rate_get(&sr);
    size_t n = 0;
    n += (size_t)snprintf(j + n, sizeof j - n, "{");
    if (s_mtu_saved) {
        n += (size_t)snprintf(j + n, sizeof j - n, "\"max_mtu\":%u,", (unsigned)s_mtu_saved);
    }
    n += (size_t)snprintf(j + n, sizeof j - n,
                          "\"io_capability\":\"%s\",\"mitm\":%s,"
                          "\"scan_idle_interval_ms\":%u,\"scan_idle_window_ms\":%u,"
                          "\"scan_conn_interval_ms\":%u,\"scan_conn_window_ms\":%u,"
                          "\"connect_retries\":%u",
                          bond_io_name(), bond_mitm() ? "true" : "false",
                          (unsigned)sr.idle_interval_ms, (unsigned)sr.idle_window_ms,
                          (unsigned)sr.conn_interval_ms, (unsigned)sr.conn_window_ms,
                          (unsigned)sr.connect_retries);
#if CONFIG_BT_PERIPHERAL
    n += (size_t)snprintf(j + n, sizeof j - n,
                          ",\"ble_discoverable\":%s,\"ble_disc_mode\":\"%s\","
                          "\"ble_boot_timeout_s\":%lu,\"ble_adv_interval_ms\":%u,\"ble_smp\":%s,\"ble_ws\":%s",
                          bt_adv_is_discoverable() ? "true" : "false",
                          bt_disc_mode_name(bt_adv_get_disc_mode()),
                          (unsigned long)bt_adv_get_boot_timeout_s(),
                          (unsigned)bt_adv_get_default_interval_ms(),
                          gatt_server_smp_enabled() ? "true" : "false",
                          gatt_server_ws_enabled() ? "true" : "false");
#endif
#if CONFIG_BT_CLASSIC && !CONFIG_BT_CLASSIC_NAP
    n += (size_t)snprintf(j + n, sizeof j - n, ",\"classic_discoverable\":%s",
                          s_classic_discoverable ? "true" : "false");
#endif
    n += (size_t)snprintf(j + n, sizeof j - n, "}\n");
    if (n >= sizeof j) { return false; }
    if (!cfg_file_write(BT_CFG_PATH, j)) { return false; }
    s_cfg_dirty = false;
    return true;
}

static void scan_rate_load(void) {
    char buf[384];
    if (!cfg_file_read(BT_CFG_PATH, buf, sizeof buf)) { return; }
    le_scan_rate_t sr;
    le_scan_rate_get(&sr);
    bool any = false;
    long v = 0;
    if (api_json_int(buf, "scan_idle_interval_ms", &v) && v >= 30 && v <= 2000) {
        sr.idle_interval_ms = (uint16_t)v; any = true;
    }
    if (api_json_int(buf, "scan_idle_window_ms", &v) && v >= 10 && v <= 2000) {
        sr.idle_window_ms = (uint16_t)v; any = true;
    }
    if (api_json_int(buf, "scan_conn_interval_ms", &v) && v >= 30 && v <= 2000) {
        sr.conn_interval_ms = (uint16_t)v; any = true;
    }
    if (api_json_int(buf, "scan_conn_window_ms", &v) && v >= 10 && v <= 2000) {
        sr.conn_window_ms = (uint16_t)v; any = true;
    }
    if (api_json_int(buf, "connect_retries", &v) && v >= 0 && v <= 5) {
        sr.connect_retries = (uint8_t)v; any = true;
    }
    if (sr.idle_window_ms > sr.idle_interval_ms) { sr.idle_window_ms = sr.idle_interval_ms; }
    if (sr.conn_window_ms > sr.conn_interval_ms) { sr.conn_window_ms = sr.conn_interval_ms; }
    if (any && le_scan_rate_set(&sr)) {
        printf("bt: scan rate idle %u/%u ms, conn %u/%u ms, retries %u (cfg/bt.json)\n",
               (unsigned)sr.idle_window_ms, (unsigned)sr.idle_interval_ms,
               (unsigned)sr.conn_window_ms, (unsigned)sr.conn_interval_ms,
               (unsigned)sr.connect_retries);
    }
}

/* The pairing half of cfg/bt.json, applied once the SM is up (bond_init). */
static void io_load(void) {
    char buf[256];
    if (!cfg_file_read(BT_CFG_PATH, buf, sizeof buf)) { return; }
    char io[24];
    bool have_io = api_json_str(buf, "io_capability", io, sizeof io);
    bool mb = false;
    int mitm = api_json_bool(buf, "mitm", &mb) ? (mb ? 1 : 0) : -1;
    if ((have_io || mitm >= 0) && bond_set_io(have_io ? io : NULL, mitm)) {
        printf("bt: pairing as %s, MITM %s (cfg/bt.json)\n", bond_io_name(), bond_mitm() ? "on" : "off");
    }
}

static void mtu_load(void) {
    char buf[256];
    if (!cfg_file_read(BT_CFG_PATH, buf, sizeof buf)) { return; }
    long v = 0;
    if (!api_json_int(buf, "max_mtu", &v) || v < MTU_MIN || v > l2cap_max_mtu()) { return; }
    s_mtu_saved = (uint16_t)v;
    if (v < l2cap_max_mtu()) { l2cap_set_max_le_mtu((uint16_t)v); }
    printf("bt: ATT MTU %u requested (cfg/bt.json)\n", (unsigned)l2cap_max_le_mtu());
}

static void discoverable_load(void) {
#if CONFIG_BT_PERIPHERAL || (CONFIG_BT_CLASSIC && !CONFIG_BT_CLASSIC_NAP)
    char buf[512];
    bool have = cfg_file_read(BT_CFG_PATH, buf, sizeof buf);
#if CONFIG_BT_PERIPHERAL
    if (have) {
        long iv = 0;
        if (api_json_int(buf, "ble_boot_timeout_s", &iv) &&
            iv >= (long)BT_BOOT_TIMEOUT_MIN_S && iv <= (long)BT_BOOT_TIMEOUT_MAX_S) {
            bt_adv_set_boot_timeout_s((uint32_t)iv);
        }
        if (api_json_int(buf, "ble_adv_interval_ms", &iv) &&
            iv >= (long)BT_ADV_INT_MIN_MS && iv <= (long)BT_ADV_INT_MAX_MS) {
            bt_adv_set_default_interval_ms((uint16_t)iv);
        }
        bool smp = false;
        if (api_json_bool(buf, "ble_smp", &smp) && smp) {
            const char *err = NULL;
            if (gatt_server_set_smp(true, &err)) {
                printf("bt: system MCUmgr BLE SMP on (cfg/bt.json)\n");
            }
        }
        bool ws = true;
        (void)api_json_bool(buf, "ble_ws", &ws);
        if (ws) {
            const char *err = NULL;
            (void)gatt_server_set_ws(true, &err);
        }
        char mode_s[20];
        bt_disc_mode_t mode = BT_DISC_NEVER;
        bool ble = false;
        if (api_json_str(buf, "ble_disc_mode", mode_s, sizeof mode_s) &&
            bt_disc_mode_parse(mode_s, &mode)) {
            bt_adv_set_disc_mode(mode);
            printf("bt: BLE peripheral discovery mode %s (cfg/bt.json)\n", bt_disc_mode_name(mode));
        } else if (api_json_bool(buf, "ble_discoverable", &ble) && ble) {
            bt_adv_set_discoverable(true);
            printf("bt: BLE peripheral discoverable on (cfg/bt.json)\n");
        }
    } else {
        const char *err = NULL;
        (void)gatt_server_set_ws(true, &err);
    }
#endif
#if CONFIG_BT_CLASSIC && !CONFIG_BT_CLASSIC_NAP
    bool cl = false;
    if (have && api_json_bool(buf, "classic_discoverable", &cl)) {
        s_classic_discoverable = cl;
    }
    gap_discoverable_control(s_classic_discoverable ? 1 : 0);
    if (s_classic_discoverable) {
        printf("bt: Classic discoverable on (cfg/bt.json)\n");
    }
#endif
#endif
}

static void op_bt_mtu(const char *params, api_reply_fn reply, void *ctx, long id) {
    long want = 0;
    bool reboot_needed = false;
    if (api_json_int(params, "max_mtu", &want)) {
        if (want < MTU_MIN || want > l2cap_max_mtu()) {
            char e[80];
            snprintf(e, sizeof e, "max_mtu is %d..%u on this build", MTU_MIN, (unsigned)l2cap_max_mtu());
            api_reply_err(reply, ctx, id, "bad_request", e);
            return;
        }
        uint16_t was = s_mtu_saved;
        s_mtu_saved = (uint16_t)want;
        if (!cfg_save()) {
            s_mtu_saved = was;
            api_reply_err(reply, ctx, id, "fs_error", "could not save " BT_CFG_PATH);
            return;
        }
        s_mtu_saved = (uint16_t)want;
        if (want < l2cap_max_mtu()) { l2cap_set_max_le_mtu((uint16_t)want); }
        else { reboot_needed = l2cap_max_le_mtu() != l2cap_max_mtu(); }
    }
    char *r = api_scratch();
    size_t cap = api_scratch_size();
    size_t n = (size_t)snprintf(r, cap,
        "{\"max_mtu\":%u,\"ceiling\":%u,\"saved\":%u,\"reboot_needed\":%s,\"links\":[",
        (unsigned)l2cap_max_le_mtu(), (unsigned)l2cap_max_mtu(), (unsigned)s_mtu_saved,
        reboot_needed ? "true" : "false");
    bool first = true;
    for (size_t i = 0; i < bt_registry_count() && n + 48 < cap; i++) {
        bt_device_t *d = bt_registry_at(i);
        if (!d || !d->connected) { continue; }
        uint16_t mtu = 0;
        gatt_client_get_mtu(d->con_handle, &mtu);
        n += (size_t)snprintf(r + n, cap - n, "%s{\"addr\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"mtu\":%u}",
                              first ? "" : ",", d->addr[0], d->addr[1], d->addr[2], d->addr[3],
                              d->addr[4], d->addr[5], (unsigned)mtu);
        first = false;
    }
    snprintf(r + n, cap - n, "]}");
    api_reply_ok(reply, ctx, id, r);
}

#if CONFIG_BT_PERIPHERAL
static void ble_ws_reply(const char *line, void *ctx) {
    uintptr_t tag = (uintptr_t)ctx;
    if (!tag) { return; }
    uint16_t con = (uint16_t)(tag - 1u);
    gatt_server_ws_send_line(con, line);
}
bool ble_ws_get_sub_mask(api_reply_fn reply, void *ctx, uint16_t *out) {
    if (reply != ble_ws_reply || !ctx) { return false; }
    uint16_t con = (uint16_t)((uintptr_t)ctx - 1u);
    return gatt_server_ws_get_sub_mask(con, out);
}
bool ble_ws_set_sub_mask(api_reply_fn reply, void *ctx, uint16_t mask) {
    if (reply != ble_ws_reply || !ctx) { return false; }
    uint16_t con = (uint16_t)((uintptr_t)ctx - 1u);
    return gatt_server_ws_set_sub_mask(con, mask);
}
pipe_sub_t *ble_ws_pipe_sub(api_reply_fn reply, void *ctx) {
    if (reply != ble_ws_reply || !ctx) { return NULL; }
    uint16_t con = (uint16_t)((uintptr_t)ctx - 1u);
    return gatt_server_ws_pipe_sub(con);
}
pipe_ref_t ble_ws_pipe_ref(api_reply_fn reply, void *ctx) {
    pipe_ref_t r = {0, 0, 0, 0};
    if (reply != ble_ws_reply || !ctx) { return r; }
    uint16_t con = (uint16_t)((uintptr_t)ctx - 1u);
    return gatt_server_ws_pipe_ref(con);
}
void ble_ws_on_disconnect_hook(uint16_t con_handle) {
    void *ctx = (void *)(uintptr_t)((uintptr_t)con_handle + 1u);
    peer_fwd_client_gone_cb(ble_ws_reply, ctx);
}
static void ble_ws_on_rx(uint16_t con, const char *line) {
    void *ctx = (void *)(uintptr_t)((uintptr_t)con + 1u);
    if (peer_fwd_handle_cb(line, ble_ws_reply, ctx)) {
        return;
    }
    api_handle_text(line, ble_ws_reply, ctx);
}
#endif

void bt_init(void) {
    l2cap_init();
    mtu_load();
    scan_rate_load();
    sm_init();
    /* SM configuration belongs to bond.c, which owns the policy. */
    gatt_client_init();
    /* A peer can query US over the same connection; without a local database
     * those reads fail. See src/bt/le/gattserver.c. */
    gatt_server_init(CONFIG_NET_HOSTNAME);

    bt_registry_reset();
    le_central_init();
    bond_init();
    io_load();
#if CONFIG_BT_CLASSIC
    classic_init();
#endif
#if CONFIG_BT_CLASSIC_NAP
    nap_init();
#endif
#if CONFIG_BT_PERIPHERAL
    bt_peripheral_init(CONFIG_NET_HOSTNAME);
    gatt_server_set_ws_handler(ble_ws_on_rx);
#endif
    discoverable_load();

    hci_cb.callback = &hci_handler;
    hci_add_event_handler(&hci_cb);
    /* Only now is it safe for anything to call into BTstack. */
    s_stack_up = true;
    /* Controller power-on is deferred to bt_power_on_tick(); see below. */
}

/*
 * Power on the BT controller once WiFi has had the shared radio to itself for
 * its initial scan + join (wifi_bt_hold). Downloading the controller firmware
 * over the shared bus concurrently with a WiFi join was wedging the radio at
 * boot (task #37) -- the LED-confirmed boot wedge that scan/connect staggering
 * alone did not fix. Fires exactly once, from the main loop. On a no-WiFi
 * build there is nothing to wait for, so it powers on immediately.
 */
void bt_power_on_tick(void) {
    if (s_cfg_dirty && cfg_save()) { s_cfg_dirty = false; }
#if CONFIG_BT_PERIPHERAL
    if (s_stack_up) {
        bt_peripheral_tick();
        gatt_server_ws_poll();
    }
#endif
    static bool powered;
    /* No BTstack this boot: hci_power_control() would call through a NULL
     * run loop. The radio failing is survivable; faulting over it is not. */
    if (!s_stack_up) { return; }
    if (powered) { return; }
#if CONFIG_NET_WIFI
    if (wifi_bt_hold()) { return; }
#endif
#if CONFIG_RADIO_ESP_C6
    if (!esp_c6_spi_ready()) { return; }
#endif
    powered = true;
    hci_power_control(HCI_POWER_ON);
    printf("bt: controller power-on (WiFi has had its turn)\n");
}

/* ---- ops ---------------------------------------------------------------- */

static void op_bt_state(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char result[384];
    bd_addr_t addr;
    gap_local_bd_addr(addr);
    snprintf(result, sizeof(result),
             "{\"ready\":%s,\"address\":\"%s\",\"max_links\":%d,\"ble_peripheral\":%s"
#if CONFIG_BT_PERIPHERAL
             ",\"ble_discoverable\":%s,\"ble_disc_mode\":\"%s\",\"ble_active\":%s"
             ",\"ble_boot_timeout_s\":%lu,\"ble_boot_remaining_s\":%lu"
             ",\"ble_adv_interval_ms\":%u,\"ble_smp_supported\":%s,\"ble_smp\":%s"
#endif
#if CONFIG_BT_CLASSIC
             ",\"classic_discoverable\":%s"
#endif
             "}",
             s_ready ? "true" : "false", bd_addr_to_str(addr), CONFIG_BT_MAX_LINKS,
#if CONFIG_BT_PERIPHERAL
             "true",
             bt_adv_is_discoverable() ? "true" : "false",
             bt_disc_mode_name(bt_adv_get_disc_mode()),
             bt_adv_is_active() ? "true" : "false",
             (unsigned long)bt_adv_get_boot_timeout_s(),
             (unsigned long)bt_adv_boot_remaining_s(),
             (unsigned)bt_adv_get_default_interval_ms(),
#if CONFIG_BT_PERIPHERAL_SMP
             "true",
#else
             "false",
#endif
             gatt_server_smp_enabled() ? "true" : "false"
#else
             "false"
#endif
#if CONFIG_BT_CLASSIC
             , classic_discoverable_get() ? "true" : "false"
#endif
             );
    api_reply_ok(reply, ctx, id, result);
}

static void op_bt_scan_rate(const char *params, api_reply_fn reply, void *ctx, long id) {
    le_scan_rate_t sr;
    le_scan_rate_get(&sr);
    bool changed = false;
    long v = 0;
    if (params) {
        if (api_json_int(params, "idle_interval_ms", &v)) {
            if (v < 30 || v > 2000) {
                api_reply_err(reply, ctx, id, "invalid", "idle_interval_ms must be 30..2000");
                return;
            }
            sr.idle_interval_ms = (uint16_t)v;
            changed = true;
        }
        if (api_json_int(params, "idle_window_ms", &v)) {
            if (v < 10 || v > 2000) {
                api_reply_err(reply, ctx, id, "invalid", "idle_window_ms must be 10..2000");
                return;
            }
            sr.idle_window_ms = (uint16_t)v;
            changed = true;
        }
        if (api_json_int(params, "conn_interval_ms", &v)) {
            if (v < 30 || v > 2000) {
                api_reply_err(reply, ctx, id, "invalid", "conn_interval_ms must be 30..2000");
                return;
            }
            sr.conn_interval_ms = (uint16_t)v;
            changed = true;
        }
        if (api_json_int(params, "conn_window_ms", &v)) {
            if (v < 10 || v > 2000) {
                api_reply_err(reply, ctx, id, "invalid", "conn_window_ms must be 10..2000");
                return;
            }
            sr.conn_window_ms = (uint16_t)v;
            changed = true;
        }
        if (api_json_int(params, "connect_retries", &v)) {
            if (v < 0 || v > 5) {
                api_reply_err(reply, ctx, id, "invalid", "connect_retries must be 0..5");
                return;
            }
            sr.connect_retries = (uint8_t)v;
            changed = true;
        }
    }
    if (changed) {
        if (sr.idle_window_ms > sr.idle_interval_ms || sr.conn_window_ms > sr.conn_interval_ms) {
            api_reply_err(reply, ctx, id, "invalid", "scan window cannot exceed scan interval");
            return;
        }
        if (!le_scan_rate_set(&sr)) {
            api_reply_err(reply, ctx, id, "invalid", "invalid scan rate parameters");
            return;
        }
        s_cfg_dirty = true;
    }
    le_scan_rate_get(&sr);
    unsigned idle_pct = (unsigned)(((uint32_t)sr.idle_window_ms * 100u + sr.idle_interval_ms / 2u) / sr.idle_interval_ms);
    unsigned conn_pct = (unsigned)(((uint32_t)sr.conn_window_ms * 100u + sr.conn_interval_ms / 2u) / sr.conn_interval_ms);
    char r[224];
    snprintf(r, sizeof r,
             "{\"idle_interval_ms\":%u,\"idle_window_ms\":%u,\"idle_duty_pct\":%u,"
             "\"conn_interval_ms\":%u,\"conn_window_ms\":%u,\"conn_duty_pct\":%u,"
             "\"connect_retries\":%u}",
             (unsigned)sr.idle_interval_ms, (unsigned)sr.idle_window_ms, idle_pct,
             (unsigned)sr.conn_interval_ms, (unsigned)sr.conn_window_ms, conn_pct,
             (unsigned)sr.connect_retries);
    api_reply_ok(reply, ctx, id, r);
}

static void op_bt_discoverable(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool want_ble = false;
    bool has_ble = params && api_json_bool(params, "ble", &want_ble);
    char mode_s[20] = "";
    bool has_mode = params && api_json_str(params, "ble_mode", mode_s, sizeof mode_s);
    long want_boot_s = 0;
    bool has_boot_s = params && api_json_int(params, "ble_boot_timeout_s", &want_boot_s);
    long want_adv_ms = 0;
    bool has_adv_ms = params && api_json_int(params, "ble_adv_interval_ms", &want_adv_ms);
    bool want_classic = false;
    bool has_classic = params && api_json_bool(params, "classic", &want_classic);

#if !CONFIG_BT_PERIPHERAL
    if (has_ble || has_mode || has_boot_s || has_adv_ms) {
        api_reply_err(reply, ctx, id, "unsupported", "BLE peripheral not enabled in this build");
        return;
    }
#endif
#if !CONFIG_BT_CLASSIC
    if (has_classic) {
        api_reply_err(reply, ctx, id, "unsupported", "Bluetooth Classic not enabled in this build");
        return;
    }
#endif

#if CONFIG_BT_PERIPHERAL
    bool want_ws = false;
    bool has_ws = params && api_json_bool(params, "ble_ws", &want_ws);
    if (has_ws) {
        const char *err = NULL;
        if (!gatt_server_set_ws(want_ws, &err)) {
            int rej = gatt_server_last_rej(NULL);
            const char *code = (rej == GATTS_REJ_SVC_EXISTS || rej == GATTS_REJ_CHR_EXISTS)
                               ? "conflict" : "failed";
            api_reply_err(reply, ctx, id, code, err ? err : "failed to toggle BLE-WS");
            return;
        }
        bt_adv_refresh();
        s_cfg_dirty = true;
    }
    if (has_boot_s) {
        if (want_boot_s < (long)BT_BOOT_TIMEOUT_MIN_S || want_boot_s > (long)BT_BOOT_TIMEOUT_MAX_S) {
            api_reply_err(reply, ctx, id, "invalid", "ble_boot_timeout_s must be 30..86400");
            return;
        }
        if ((uint32_t)want_boot_s != bt_adv_get_boot_timeout_s()) {
            bt_adv_set_boot_timeout_s((uint32_t)want_boot_s);
            s_cfg_dirty = true;
        }
    }
    if (has_adv_ms) {
        if (want_adv_ms < (long)BT_ADV_INT_MIN_MS || want_adv_ms > (long)BT_ADV_INT_MAX_MS) {
            api_reply_err(reply, ctx, id, "invalid", "ble_adv_interval_ms must be 20..10240");
            return;
        }
        if ((uint16_t)want_adv_ms != bt_adv_get_default_interval_ms()) {
            bt_adv_set_default_interval_ms((uint16_t)want_adv_ms);
            s_cfg_dirty = true;
        }
    }
    if (has_mode) {
        bt_disc_mode_t m;
        if (!bt_disc_mode_parse(mode_s, &m)) {
            api_reply_err(reply, ctx, id, "invalid", "ble_mode must be never|always|wifi|wireguard|recent_boot");
            return;
        }
#if !CONFIG_NET_WIREGUARD
        if (m == BT_DISC_WIREGUARD) {
            api_reply_err(reply, ctx, id, "unsupported", "WireGuard is not enabled in this build");
            return;
        }
#endif
        bt_adv_set_disc_mode(m);
        s_cfg_dirty = true;
    } else if (has_ble) {
        bt_disc_mode_t prev = bt_adv_get_disc_mode();
        bt_adv_set_discoverable(want_ble);
        if (bt_adv_get_disc_mode() != prev) { s_cfg_dirty = true; }
    }
#endif
#if CONFIG_BT_CLASSIC
    if (has_classic) {
        classic_discoverable_set(want_classic);
    }
#endif

    bool ble_supported = false;
    bool ble = false;
    bool ble_active = false;
    const char *ble_mode = "never";
    uint32_t boot_s = 300u;
    uint32_t boot_rem = 0;
    uint16_t adv_ms = 100u;
    bool smp_supported = false;
    bool smp_on = false;
    bool ws_on = false;
    bool wg_supported = false;
#if CONFIG_NET_WIREGUARD
    wg_supported = true;
#endif
#if CONFIG_BT_PERIPHERAL
    ble_supported = true;
    ble = bt_adv_is_discoverable();
    ble_active = bt_adv_is_active();
    ble_mode = bt_disc_mode_name(bt_adv_get_disc_mode());
    boot_s = bt_adv_get_boot_timeout_s();
    boot_rem = bt_adv_boot_remaining_s();
    adv_ms = bt_adv_get_default_interval_ms();
#if CONFIG_BT_PERIPHERAL_SMP
    smp_supported = true;
#endif
    smp_on = gatt_server_smp_enabled();
    ws_on = gatt_server_ws_enabled();
#endif
    bool classic_supported = false;
    bool classic = false;
#if CONFIG_BT_CLASSIC
    classic_supported = true;
    classic = classic_discoverable_get();
#endif

    char r[416];
    snprintf(r, sizeof r,
             "{\"ble_supported\":%s,\"ble\":%s,\"ble_active\":%s,"
             "\"ble_mode\":\"%s\",\"ble_boot_timeout_s\":%lu,\"ble_boot_remaining_s\":%lu,"
             "\"ble_adv_interval_ms\":%u,\"wireguard_supported\":%s,"
             "\"ble_smp_supported\":%s,\"ble_smp\":%s,"
             "\"ble_ws_supported\":%s,\"ble_ws\":%s,"
             "\"classic_supported\":%s,\"classic\":%s}",
             ble_supported ? "true" : "false",
             ble ? "true" : "false",
             ble_active ? "true" : "false",
             ble_mode,
             (unsigned long)boot_s,
             (unsigned long)boot_rem,
             (unsigned)adv_ms,
             wg_supported ? "true" : "false",
             smp_supported ? "true" : "false",
             smp_on ? "true" : "false",
             ble_supported ? "true" : "false",
             ws_on ? "true" : "false",
             classic_supported ? "true" : "false",
             classic ? "true" : "false");
    api_reply_ok(reply, ctx, id, r);
}

#if CONFIG_BT_PERIPHERAL
void op_bt_smp(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool want = false;
    bool has = params && api_json_bool(params, "enabled", &want);
    if (has) {
        const char *err = NULL;
        if (!gatt_server_set_smp(want, &err)) {
            int rej = gatt_server_last_rej(NULL);
            const char *code = (rej == GATTS_REJ_SVC_EXISTS || rej == GATTS_REJ_CHR_EXISTS)
                               ? "conflict" : "failed";
            api_reply_err(reply, ctx, id, code, err ? err : "failed to toggle MCUmgr BLE SMP");
            return;
        }
        bt_adv_refresh();
        s_cfg_dirty = true;
    }
    char r[96];
    snprintf(r, sizeof r, "{\"supported\":%s,\"enabled\":%s}",
#if CONFIG_BT_PERIPHERAL_SMP
             "true",
#else
             "false",
#endif
             gatt_server_smp_enabled() ? "true" : "false");
    api_reply_ok(reply, ctx, id, r);
}
#endif

/* One scratch buffer, filled and consumed within the call -- core0 is
 * single-threaded and its stack is small. */
#define list_buf   api_scratch()
#define LIST_BUF_SZ api_scratch_size()

/* Parses the optional filter object. Note what is absent: there is no way to
 * filter on a GATT service UUID, because those are invisible until after a
 * connection and a discovery. Only advertised data can be matched here. */
static void parse_filter(const char *params, le_scan_filter_t *f) {
    memset(f, 0, sizeof(*f));
    f->active = true;
    (void)api_json_bool(params, "active", &f->active);

    long rssi = 0;
    if (api_json_int(params, "rssi_min", &rssi)) {
        f->rssi_min = (int8_t)rssi;
    }
    api_json_str(params, "name_prefix", f->name_prefix, sizeof(f->name_prefix));

    char hex[24];
    if (api_json_str(params, "mfg_prefix", hex, sizeof(hex))) {
        size_t n = strlen(hex) / 2;
        if (n > sizeof(f->mfg_prefix)) {
            n = sizeof(f->mfg_prefix);
        }
        for (size_t i = 0; i < n; i++) {
            unsigned b = 0;
            sscanf(hex + i * 2, "%2x", &b);
            f->mfg_prefix[i] = (uint8_t)b;
        }
        f->mfg_prefix_len = (uint8_t)n;
    }
    char u[8];
    if (api_json_str(params, "service_uuid", u, sizeof(u))) {
        unsigned v = 0;
        if (sscanf(u, "%4x", &v) == 1) {
            f->uuid16[0] = (uint16_t)v;
            f->n_uuid16 = 1;
        }
    }
}

static void op_scan_start(const char *params, api_reply_fn reply, void *ctx, long id) {
    char transport[12] = "le";
    api_json_str(params, "transport", transport, sizeof(transport));
    if (strcmp(transport, "le") != 0) {
        api_reply_err(reply, ctx, id, "unsupported_transport",
                      "only \"le\" is built; Classic is phase 9");
        return;
    }
    if (!s_ready) {
        api_reply_err(reply, ctx, id, "not_ready", "controller is not up");
        return;
    }
    long dur = 0;
    (void)api_json_int(params, "duration_ms", &dur);

    le_scan_filter_t f;
    parse_filter(params, &f);
#if CONFIG_PEX && CONFIG_BT_LE
    /* The scheduler owns the radio. Stop drops this request only, so a
     * module that still has a burst keeps scanning afterward. */
    if (pex_scan_sched_gateway((uint32_t)(dur < 0 ? 0 : dur), f.active ? 1 : 0, &f) != PEX_OK) {
        api_reply_err(reply, ctx, id, "busy", "scan scheduler is full");
        return;
    }
#else
    le_scan_start(&f, (uint32_t)dur);
#endif

    char r[96];
    snprintf(r, sizeof(r), "{\"scanning\":true,\"active\":%s,\"duration_ms\":%ld}",
             f.active ? "true" : "false", dur);
    api_reply_ok(reply, ctx, id, r);
}

static void op_scan_stop(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
#if CONFIG_PEX && CONFIG_BT_LE
    pex_scan_sched_gateway_stop();
#else
    le_scan_stop();
#endif
    api_reply_ok(reply, ctx, id, "{\"scanning\":false}");
}

/* scan.list {offset?, limit?} -> {devices, scanning, total, next}
 *
 * PAGED. One reply is one websocket frame (WS_TX_MAX, 4 KB), and every
 * device's JSON now carries its raw advertisement and scan response, so a
 * busy room never fit in one: the old reply stopped at the buffer edge and
 * said nothing (measured: 3751 B, 24 devices, with ~46 in range). Now it
 * stops there and says where -- `next` is the offset to ask for, or null at
 * the end -- and the client walks the pages. No parameters is the first page,
 * so an older client still gets what it always got. */
static void op_scan_list(const char *params, api_reply_fn reply, void *ctx, long id) {
    long off = 0, lim = 1000;
    (void)api_json_int(params, "offset", &off);
    (void)api_json_int(params, "limit", &lim);
    if (off < 0) { off = 0; }
    if (lim < 1) { lim = 1; }
    size_t n = (size_t)snprintf(list_buf, LIST_BUF_SZ, "{\"devices\":[");
    size_t count = bt_registry_count();
    size_t i = (size_t)off;
    long sent = 0;
    bool first = true;
    static char one[768];           /* static: core0's stack is small */
    for (; i < count && sent < lim; i++) {
        bt_device_t *d = bt_registry_at(i);
        if (!d) {
            continue;
        }
        bt_device_json(d, one, sizeof(one));
        /* Room for this device AND the closing fields (~80 bytes). */
        if (n + strlen(one) + 96 >= LIST_BUF_SZ) {
            break;
        }
        n += (size_t)snprintf(list_buf + n, LIST_BUF_SZ - n, "%s%s", first ? "" : ",", one);
        first = false;
        sent++;
    }
    char next[16];
    if (i < count) { snprintf(next, sizeof next, "%u", (unsigned)i); }
    else { snprintf(next, sizeof next, "null"); }
    snprintf(list_buf + n, LIST_BUF_SZ - n, "],\"scanning\":%s,\"total\":%u,\"next\":%s}",
             le_scanning() ? "true" : "false", (unsigned)count, next);
    api_reply_ok(reply, ctx, id, list_buf);
}

/* Resolves {"device":"AA:BB:.."} to a registry entry. */
static bt_device_t *dev_param(const char *params) {
    char addr[20];
    if (!api_json_str(params, "device", addr, sizeof(addr))) {
        return NULL;
    }
    return bt_registry_by_str(addr, BT_TRANSPORT_LE);
}

static void op_dev_connect(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d) {
        api_reply_err(reply, ctx, id, "unknown_device",
                      "address not in the scan table -- scan first, so the "
                      "address type is known");
        return;
    }
    if (d->connected) {
        api_reply_ok(reply, ctx, id, "{\"connected\":true,\"already\":true}");
        return;
    }
    /* addr_type comes from the scan record. Assuming public produces a connect
     * that simply never completes against a random-address peripheral.
     * le_connect() queues behind an in-progress bring-up/WiFi hold automatically. */
    if (!le_connect(d->addr, d->addr_type)) {
        api_reply_err(reply, ctx, id, "busy", "a connection is already queued or radio unavailable");
        return;
    }
    api_reply_ok(reply, ctx, id, "{\"connecting\":true}");
}

static void op_dev_disconnect(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d || !le_disconnect(d->addr)) {
        api_reply_err(reply, ctx, id, "not_connected", "no such open connection");
        return;
    }
    api_reply_ok(reply, ctx, id, "{\"disconnecting\":true}");
}

static void op_dev_list(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    size_t n = (size_t)snprintf(list_buf, LIST_BUF_SZ, "{\"devices\":[");
    bool first = true;
    for (size_t i = 0; i < bt_registry_count(); i++) {
        bt_device_t *d = bt_registry_at(i);
        if (!d || !d->connected) {
            continue;
        }
        static char one[768];       /* static: core0's stack is small */
        bt_device_json(d, one, sizeof(one));
        if (n + strlen(one) + 4 >= LIST_BUF_SZ) {
            break;
        }
        n += (size_t)snprintf(list_buf + n, LIST_BUF_SZ - n, "%s%s", first ? "" : ",", one);
        first = false;
    }
    snprintf(list_buf + n, LIST_BUF_SZ - n, "]}");
    api_reply_ok(reply, ctx, id, list_buf);
}

static void op_gatt_tree(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d || !d->connected) {
        api_reply_err(reply, ctx, id, "not_connected", "device is not connected");
        return;
    }
    gattdb_t *db = le_db_for(d->con_handle);
    if (!db) {
        api_reply_err(reply, ctx, id, "no_database", "no GATT database for this link");
        return;
    }
    if (!db->ready) {
        /* Discovery spans many callbacks; answering from a half-built table is
         * how "characteristic not found" becomes intermittent. */
        api_reply_err(reply, ctx, id, "discovering", "discovery still in progress");
        return;
    }
    /* Paged. A device with a hundred-odd characteristics serialises to more
     * than lwIP's TCP send buffer takes in one write, and an oversized frame
     * is dropped whole rather than split -- so the summary is always small and
     * detail is fetched one service at a time. */
    char svc[8];
    if (api_json_str(params, "service", svc, sizeof(svc))) {
        long si = strtol(svc, NULL, 10);
        if (si < 0 || gattdb_service_json(db, (uint8_t)si, list_buf, LIST_BUF_SZ) == 0) {
            api_reply_err(reply, ctx, id, "no_such_service", "no service with that index");
            return;
        }
    } else {
        gattdb_summary_json(db, list_buf, LIST_BUF_SZ);
    }
    api_reply_ok(reply, ctx, id, list_buf);
}

/* Resolve a characteristic from either addressing form:
 *   {"device":..,"id":"2.1"}
 *   {"device":..,"service":"8c85...","characteristic":"8c85...","instance":0}
 * Both are accepted everywhere, and neither is an ATT handle. */
static bool resolve_chr(const char *params, bt_device_t **out_d,
                        uint8_t *svc_i, uint8_t *chr_i, const char **err) {
    bt_device_t *d = dev_param(params);
    if (!d || !d->connected) { *err = "device is not connected"; return false; }
    gattdb_t *db = le_db_for(d->con_handle);
    if (!db || !db->ready) { *err = "discovery still in progress"; return false; }

    char id[24];
    if (api_json_str(params, "id", id, sizeof(id))) {
        if (!gattdb_resolve_chr(db, id, svc_i, chr_i)) { *err = "no such path"; return false; }
    } else {
        char su[40] = "", cu[40] = "";
        api_json_str(params, "service", su, sizeof(su));
        if (!api_json_str(params, "characteristic", cu, sizeof(cu))) {
            *err = "need \"id\" or \"characteristic\""; return false;
        }
        long inst = 0;
        (void)api_json_int(params, "instance", &inst);
        if (!gattdb_find_chr(db, su, cu, (int)inst, svc_i, chr_i)) {
            *err = "no such characteristic"; return false;
        }
    }
    *out_d = d;
    return true;
}

static int unhex(const char *h, uint8_t *out, size_t cap) {
    size_t n = strlen(h) / 2;
    if (n > cap) { n = cap; }
    for (size_t i = 0; i < n; i++) {
        unsigned b = 0;
        if (sscanf(h + i * 2, "%2x", &b) != 1) { return -1; }
        out[i] = (uint8_t)b;
    }
    return (int)n;
}

static void op_gatt_read(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d; uint8_t si, ci; const char *err = NULL;
    if (!resolve_chr(params, &d, &si, &ci, &err)) {
        api_reply_err(reply, ctx, id, "bad_target", err); return;
    }
    int rc = le_read(d->addr, si, ci);
    if (rc == -5) {
        /* Not "busy" any more: operations are queued, so the only way to be
         * refused is a queue that is genuinely full -- which means the
         * caller is issuing faster than the link can drain. */
        api_reply_err(reply, ctx, id, "queue_full",
                      "this link's GATT operation queue is full");
        return;
    }
    if (rc != 0) {
        api_reply_err(reply, ctx, id, "read_failed", "the stack refused the read"); return;
    }
    /* The value arrives as a char.value event with source "read": one shape for
     * a value however it was produced, rather than two. */
    api_reply_ok(reply, ctx, id, "{\"reading\":true}");
}

static void op_gatt_write(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d; uint8_t si, ci; const char *err = NULL;
    if (!resolve_chr(params, &d, &si, &ci, &err)) {
        api_reply_err(reply, ctx, id, "bad_target", err); return;
    }
    char hex[1024];
    if (!api_json_str(params, "value", hex, sizeof(hex))) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"value\" as a hex string"); return;
    }
    static uint8_t buf[512];
    int n = unhex(hex, buf, sizeof(buf));
    if (n < 0) {
        api_reply_err(reply, ctx, id, "bad_request", "\"value\" is not valid hex"); return;
    }
    bool with_response = true;
    (void)api_json_bool(params, "response", &with_response);
    int rc = le_write(d->addr, si, ci, buf, (uint16_t)n, with_response, false);
    if (rc == -5) {
        /* Not "busy" any more: operations are queued, so the only way to be
         * refused is a queue that is genuinely full -- which means the
         * caller is issuing faster than the link can drain. */
        api_reply_err(reply, ctx, id, "queue_full",
                      "this link's GATT operation queue is full");
        return;
    }
    if (rc != 0) {
        api_reply_err(reply, ctx, id, "write_failed", "the stack refused the write"); return;
    }
    char r[64];
    snprintf(r, sizeof(r), "{\"written\":%d,\"response\":%s}", n, with_response ? "true" : "false");
    api_reply_ok(reply, ctx, id, r);
}

static void op_gatt_subscribe(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d; uint8_t si, ci; const char *err = NULL;
    if (!resolve_chr(params, &d, &si, &ci, &err)) {
        api_reply_err(reply, ctx, id, "bad_target", err); return;
    }
    char mode[12] = "notify";
    api_json_str(params, "mode", mode, sizeof(mode));
    int m = strcmp(mode, "indicate") == 0 ? 2 : strcmp(mode, "off") == 0 ? 0 : 1;
    int rc = le_subscribe(d->addr, si, ci, m);
    if (rc == -5) {
        /* Not "busy" any more: operations are queued, so the only way to be
         * refused is a queue that is genuinely full -- which means the
         * caller is issuing faster than the link can drain. */
        api_reply_err(reply, ctx, id, "queue_full",
                      "this link's GATT operation queue is full");
        return;
    }
    if (rc != 0) {
        api_reply_err(reply, ctx, id, "subscribe_failed", "the stack refused the CCCD write"); return;
    }
    char r[64];
    snprintf(r, sizeof(r), "{\"mode\":\"%s\"}", mode);
    api_reply_ok(reply, ctx, id, r);
}

static void op_bond_policy(const char *params, api_reply_fn reply, void *ctx, long id) {
    char name[16];
    if (api_json_str(params, "policy", name, sizeof(name)) && !bond_set_policy(name)) {
        api_reply_err(reply, ctx, id, "bad_request", "policy is never|on_demand|always");
        return;
    }
    char r[64];
    snprintf(r, sizeof(r), "{\"policy\":\"%s\"}", bond_policy_name(bond_policy()));
    api_reply_ok(reply, ctx, id, r);
}

static void op_bond_pair(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d || !d->connected) {
        api_reply_err(reply, ctx, id, "not_connected", "connect first"); return;
    }
    if (!bond_request(d->con_handle)) {
        api_reply_err(reply, ctx, id, "refused", "bond policy is \"never\""); return;
    }
    api_reply_ok(reply, ctx, id, "{\"pairing\":true}");
}

/* bond.passkey {device, passkey 0..999999} answers security.passkey_request;
 * {device, cancel:true} refuses to pair instead. */
static void op_bond_passkey(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d || !d->connected) {
        api_reply_err(reply, ctx, id, "not_connected", "need a connected device"); return;
    }
    bool cancel = false;
    if (api_json_bool(params, "cancel", &cancel) && cancel) {
        bond_decline(d->con_handle, "api");
        api_reply_ok(reply, ctx, id, "{\"declined\":true}");
        return;
    }
    long pk = 0;
    if (!api_json_int(params, "passkey", &pk) || pk < 0 || pk > 999999) {
        api_reply_err(reply, ctx, id, "bad_request", "passkey is 0..999999"); return;
    }
    bond_supply_passkey(d->con_handle, (uint32_t)pk, "api");
    api_reply_ok(reply, ctx, id, "{\"supplied\":true}");
}

/* bond.confirm {device, accept} answers security.numeric_comparison. */
static void op_bond_confirm(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d || !d->connected) {
        api_reply_err(reply, ctx, id, "not_connected", "need a connected device"); return;
    }
    bool accept = false;
    (void)api_json_bool(params, "accept", &accept);
    bond_confirm(d->con_handle, accept, "api");
    api_reply_ok(reply, ctx, id, accept ? "{\"accepted\":true}" : "{\"accepted\":false}");
}

/* bond.io {io_capability?, mitm?}: what this gateway declares for pairing.
 * Saved to cfg/bt.json and used from the next pairing on. */
static void op_bond_io(const char *params, api_reply_fn reply, void *ctx, long id) {
    char io[24];
    bool have_io = api_json_str(params, "io_capability", io, sizeof io);
    bool mb = false;
    int mitm = api_json_bool(params, "mitm", &mb) ? (mb ? 1 : 0) : -1;
    if (have_io || mitm >= 0) {
        if (!bond_set_io(have_io ? io : NULL, mitm)) {
            api_reply_err(reply, ctx, id, "bad_request",
                "io_capability is no_input_no_output|display_only|display_yes_no|keyboard_only|keyboard_display");
            return;
        }
        if (!cfg_save()) {
            api_reply_err(reply, ctx, id, "fs_error", "could not save " BT_CFG_PATH); return;
        }
    }
    char r[256];
    snprintf(r, sizeof r, "{\"io_capability\":\"%s\",\"mitm\":%s,\"options\":"
             "[\"no_input_no_output\",\"display_only\",\"display_yes_no\",\"keyboard_only\",\"keyboard_display\"]}",
             bond_io_name(), bond_mitm() ? "true" : "false");
    api_reply_ok(reply, ctx, id, r);
}

static void op_bond_list(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char r[1024];
    size_t n = (size_t)snprintf(r, sizeof(r), "{\"policy\":\"%s\",\"io_capability\":\"%s\",\"mitm\":%s,\"bonds\":",
                                bond_policy_name(bond_policy()), bond_io_name(), bond_mitm() ? "true" : "false");
    n += bond_list_json(r + n, sizeof(r) - n);
    snprintf(r + n, sizeof(r) - n, "}");
    api_reply_ok(reply, ctx, id, r);
}

static void op_bond_remove(const char *params, api_reply_fn reply, void *ctx, long id) {
    char addr[24];
    /* The scan registry only knows LE devices seen this boot. A Classic
     * phone, or an LE bond that is not in the scan table, is still stored. */
    if (!api_json_str(params, "device", addr, sizeof addr) || !bond_forget(addr)) {
        api_reply_err(reply, ctx, id, "not_found", "no stored bond for that device"); return;
    }
    api_reply_ok(reply, ctx, id, "{\"removed\":true}");
}

/* The local database over the API too -- the registry's rule is that nothing
 * is reachable from only one front-end. */
static void op_gattsrv_describe(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    gatt_server_json(list_buf, LIST_BUF_SZ);
    api_reply_ok(reply, ctx, id, list_buf);
}

/* unhandled: the bt.unhandled event. link: Classic/BNEP lines on the console.
 * Neither is stored. Both come back on after a reboot. */
static void op_bt_trace(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool on;
    if (api_json_bool(params, "unhandled", &on)) { s_trace_unhandled = on; }
    if (api_json_bool(params, "link", &on)) { s_link_log = on; }
    char r[128];
    snprintf(r, sizeof(r), "{\"unhandled\":%s,\"seen\":%lu,\"link\":%s}",
             s_trace_unhandled ? "true" : "false", (unsigned long)s_unhandled_count,
             s_link_log ? "true" : "false");
    api_reply_ok(reply, ctx, id, r);
}

static void op_gatt_mtu(const char *params, api_reply_fn reply, void *ctx, long id) {
    bt_device_t *d = dev_param(params);
    if (!d) {
        api_reply_err(reply, ctx, id, "unknown_device", "unknown device");
        return;
    }
    if (!d->connected) {
        api_reply_err(reply, ctx, id, "not_connected", "device is not connected");
        return;
    }
    long want = 0;
    if (!api_json_int(params, "mtu", &want)) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"mtu\": 23..ceiling");
        return;
    }
    uint16_t ceil_mtu = l2cap_max_mtu();
    if (want < MTU_MIN || want > ceil_mtu) {
        char e[80];
        snprintf(e, sizeof e, "mtu must be %d..%u on this build", MTU_MIN, (unsigned)ceil_mtu);
        api_reply_err(reply, ctx, id, "bad_request", e);
        return;
    }
    uint16_t old_mtu = 0;
    int rc = le_request_mtu(d->addr, (uint16_t)want, &old_mtu);
    if (rc == -1) {
        api_reply_err(reply, ctx, id, "not_connected", "device is not connected");
        return;
    }
    if (rc == -2) {
        api_reply_err(reply, ctx, id, "busy", "an MTU request is already in progress");
        return;
    }
    if (rc == -4) {
        char b[288];
        snprintf(b, sizeof b,
                 "{\"requesting\":false,\"changed\":false,\"reboot_needed\":true,"
                 "\"previous\":%u,\"requested\":%u,\"mtu\":%u,\"ceiling\":%u,"
                 "\"message\":\"Raising back to ceiling (%u) requires a gateway reboot; 23..%u can be requested live\"}",
                 (unsigned)old_mtu, (unsigned)want, (unsigned)old_mtu, (unsigned)ceil_mtu,
                 (unsigned)ceil_mtu, (unsigned)(ceil_mtu - 1u));
        api_reply_ok(reply, ctx, id, b);
        return;
    }
    if (rc < 0) {
        api_reply_err(reply, ctx, id, "failed", "could not request MTU");
        return;
    }
    char b[160];
    snprintf(b, sizeof b,
             "{\"requesting\":true,\"previous\":%u,\"requested\":%u,\"ceiling\":%u}",
             (unsigned)old_mtu, (unsigned)want, (unsigned)ceil_mtu);
    api_reply_ok(reply, ctx, id, b);
}

static const op_def_t bt_ops[] = {
    { "gatt_server.describe", op_gattsrv_describe },
    { "bt.trace",             op_bt_trace },
    { "bond.policy",  op_bond_policy },
    { "bond.pair",    op_bond_pair },
    { "bond.passkey", op_bond_passkey },
    { "bond.confirm", op_bond_confirm },
    { "bond.io",      op_bond_io },
    { "bond.list",    op_bond_list },
    { "bond.remove",  op_bond_remove },
    { "gatt.read",      op_gatt_read },
    { "gatt.write",     op_gatt_write },
    { "gatt.subscribe", op_gatt_subscribe },
    { "gatt.mtu",       op_gatt_mtu },
    { "dev.connect",    op_dev_connect },
    { "dev.disconnect", op_dev_disconnect },
    { "dev.list",       op_dev_list },
    { "gatt.tree",      op_gatt_tree },
    { "bt.state",        op_bt_state },
    { "bt.discoverable", op_bt_discoverable },
    { "bt.mtu",          op_bt_mtu },
    { "bt.scan_rate",    op_bt_scan_rate },
    { "scan.start", op_scan_start },
    { "scan.stop",  op_scan_stop },
    { "scan.list",  op_scan_list },
#if CONFIG_BT_CLASSIC
    { "classic.scan",       op_classic_scan },
    { "classic.connect",    op_classic_connect },
    { "classic.state",      op_classic_state },
    { "classic.disconnect", op_classic_disconnect },
    { "classic.send",       op_classic_send },
    { "classic.pin",        op_classic_pin },
    { "classic.passkey",    op_classic_passkey },
    { "classic.confirm",    op_classic_confirm },
#endif
#if CONFIG_BT_CLASSIC_NAP
    { "classic.nap", op_classic_nap },
#endif
#if CONFIG_BT_PERIPHERAL
    { "bt.smp", op_bt_smp },
#endif
    { NULL, NULL }
};

static const char *const bt_topics[] = {
    "dev.connected", "dev.disconnected", "scan.device", "scan.done",
    "gatt.discovered", "gatt.mtu", "char.value",
    "security.required", "security.bonded", "security.failed",
    "security.passkey_request", "security.numeric_comparison",
    "security.passkey_display", "security.passkey_cancel", "security.answered",
    "bt.unhandled",
#if CONFIG_BT_CLASSIC
    "classic.device", "classic.state", "classic.pin", "classic.passkey",
    "classic.confirm", "classic.rx",
#endif
    NULL
};

const op_module_t op_module_bt = {
    .ns = "bt", .ops = bt_ops, .topics = bt_topics, .init = NULL
};
