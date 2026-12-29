#include "pui_transport.h"
#include <stdio.h>
#include <string.h>

/* BTGW Custom 128-bit PUI Service & Channel Characteristics (RFC 4122 BE order)
 * Service:      b7600001-5055-4900-8000-00805f9b34fb
 * PUI_TO_GW:    b7600002-5055-4900-8000-00805f9b34fb
 * PUI_TO_WATCH: b7600003-5055-4900-8000-00805f9b34fb
 */
static const Uuid PUI_SVC_UUID = {
  0xb7, 0x60, 0x00, 0x01, 0x50, 0x55, 0x49, 0x00,
  0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb
};
static const Uuid PUI_TO_GW_UUID = {
  0xb7, 0x60, 0x00, 0x02, 0x50, 0x55, 0x49, 0x00,
  0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb
};
static const Uuid PUI_TO_WATCH_UUID = {
  0xb7, 0x60, 0x00, 0x03, 0x50, 0x55, 0x49, 0x00,
  0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb
};

/* Little-endian on-air 128-bit UUID bytes for advertisement matching */
static const uint8_t PUI_SVC_UUID_LE[16] = {
  0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
  0x00, 0x49, 0x55, 0x50, 0x01, 0x00, 0x60, 0xb7
};

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
#define TX_QUEUE_SLOTS 4
#else
#define TX_QUEUE_SLOTS 2
#endif
#define TX_MSG_MAX     256
#define SCAN_MS        10000
#define CONN_TIMEOUT   5000

typedef struct {
  uint16_t len;
  char     buf[TX_MSG_MAX];
} tx_slot_t;

static pui_msg_rx_cb_t  s_on_rx;
static pui_state_cb_t   s_on_state;
static pui_xport_kind_t s_kind = PUI_XPORT_NONE;
static pui_link_state_t s_state = PUI_LINK_IDLE;
static char             s_detail[36];
static uint32_t         s_rpc_id = 1;

static bool             s_ble_supported = false;
static bool             s_ble_open = false;
static bool             s_appmsg_open = false;
static bool             s_auto_connect = false;
static bool             s_sub_sent = false;
static uint32_t         s_sub_rpc_id = 0;

static tx_slot_t        s_txq[TX_QUEUE_SLOTS];
static uint8_t          s_tx_head = 0;
static uint8_t          s_tx_count = 0;
static bool             s_tx_inflight = false;

static pui_scan_board_t s_scan[PUI_SCAN_MAX_BOARDS];
static uint8_t          s_scan_count = 0;
static AppTimer        *s_retry_timer = NULL;

static void set_state(pui_link_state_t st, const char *detail) {
  s_state = st;
  if (detail) {
    strncpy(s_detail, detail, sizeof(s_detail) - 1);
    s_detail[sizeof(s_detail) - 1] = '\0';
  }
  if (s_on_state) s_on_state(s_state, s_kind);
}

static void fmt_mac(const uint8_t b[6], char out[18]) {
  snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
           b[0], b[1], b[2], b[3], b[4], b[5]);
}

static void txq_clear(void) {
  s_tx_head = 0;
  s_tx_count = 0;
  s_tx_inflight = false;
}

static void txq_pump(void);

static void retry_timer_cb(void *ctx) {
  (void)ctx;
  s_retry_timer = NULL;
  txq_pump();
}

static void txq_pump(void) {
  if (s_tx_inflight || s_tx_count == 0) return;
  tx_slot_t *slot = &s_txq[s_tx_head];

  if (s_kind == PUI_XPORT_BLE) {
    if (s_state != PUI_LINK_SUBSCRIBING && s_state != PUI_LINK_READY) return;
    BLECentralStatus st = ble_central_channel_send((const uint8_t *)slot->buf, slot->len);
    if (st == BLECentralStatusOk) {
      s_tx_inflight = true;
    } else if (st == BLECentralStatusBusy) {
      if (!s_retry_timer) s_retry_timer = app_timer_register(120, retry_timer_cb, NULL);
    } else {
      /* Drop unsendable frame */
      s_tx_head = (uint8_t)((s_tx_head + 1) % TX_QUEUE_SLOTS);
      s_tx_count--;
    }
    return;
  }

  if (s_kind == PUI_XPORT_APPMESSAGE && s_appmsg_open) {
    DictionaryIterator *iter = NULL;
    AppMessageResult res = app_message_outbox_begin(&iter);
    if (res != APP_MSG_OK || !iter) {
      if (!s_retry_timer) s_retry_timer = app_timer_register(150, retry_timer_cb, NULL);
      return;
    }
    dict_write_cstring(iter, MESSAGE_KEY_PUI_MSG, slot->buf);
    res = app_message_outbox_send();
    if (res == APP_MSG_OK) {
      s_tx_inflight = true;
    } else {
      if (!s_retry_timer) s_retry_timer = app_timer_register(200, retry_timer_cb, NULL);
    }
  }
}

static void txq_on_done(bool ok) {
  (void)ok;
  s_tx_inflight = false;
  if (s_tx_count > 0) {
    s_tx_head = (uint8_t)((s_tx_head + 1) % TX_QUEUE_SLOTS);
    s_tx_count--;
  }
  txq_pump();
}

static void send_pipe_v2_handshake(void) {
  s_sub_sent = true;
  s_sub_rpc_id = pui_transport_next_id();
  char buf[180];
  int n = snprintf(buf, sizeof(buf),
                   "{\"id\":%lu,\"op\":\"sys.sub\",\"params\":{"
                   "\"mode\":\"replace\",\"core\":[\"sys\",\"pex_meta\"],"
                   "\"pex\":{\"pebble_ui\":\"*\"},\"min_interval_ms\":1000}}",
                   (unsigned long)s_sub_rpc_id);
  set_state(PUI_LINK_SUBSCRIBING, "Subscribing PUI...");
  if (n > 0) pui_transport_send(buf, (size_t)n);
}

static void handle_incoming_json(const char *json, size_t len) {
  if (!json || len < 2) return;
  /* Detect sys.sub reply to transition SUBSCRIBING -> READY */
  if (s_state == PUI_LINK_SUBSCRIBING && s_sub_sent) {
    uint32_t rid = 0;
    if (pui_json_get_uint(json, len, "id", &rid) && rid == s_sub_rpc_id) {
      set_state(PUI_LINK_READY,
                s_kind == PUI_XPORT_BLE ? "BLE Direct" : "AppMessage");
    }
  }
  if (s_on_rx) s_on_rx(json, len);
}

/* ---- Scenario 1: Pebble BLE Central Handlers ---- */
static void parse_adv(const BLECentralAdvertisement *adv, bool *has_pui, char name[20]) {
  *has_pui = false;
  name[0] = '\0';
  size_t i = 0;
  while (i + 1 < adv->length) {
    uint8_t flen = adv->data[i];
    if (flen == 0 || i + 1 + flen > adv->length) break;
    uint8_t ad_type = adv->data[i + 1];
    const uint8_t *val = &adv->data[i + 2];
    uint8_t vlen = (uint8_t)(flen - 1);

    if ((ad_type == 0x06 || ad_type == 0x07) && vlen >= 16) {
      for (uint8_t off = 0; off + 16 <= vlen; off += 16) {
        if (memcmp(val + off, PUI_SVC_UUID_LE, 16) == 0) {
          *has_pui = true;
        }
      }
    } else if ((ad_type == 0x08 || ad_type == 0x09) && vlen > 0) {
      size_t n = vlen < 19 ? vlen : 19;
      memcpy(name, val, n);
      name[n] = '\0';
    }
    i += (size_t)flen + 1;
  }
}

static void ble_connect_addr(const BLECentralAddress *addr, const char *name) {
  txq_clear();
  s_sub_sent = false;
  pui_settings_t *st = pui_cache_settings_mut();
  memcpy(st->target_mac, addr->bytes, 6);
  st->target_addr_type = addr->type;
  st->has_target_mac = 1;
  if (name && name[0]) {
    strncpy(st->target_name, name, sizeof(st->target_name) - 1);
    st->target_name[sizeof(st->target_name) - 1] = '\0';
  }
  pui_cache_settings_save();

  set_state(PUI_LINK_CONNECTING, name && name[0] ? name : "Connecting...");
  BLECentralStatus rc = ble_central_connect(addr, CONN_TIMEOUT);
  if (rc != BLECentralStatusOk) {
    set_state(PUI_LINK_ERROR, "Connect failed");
  }
}

static void prv_scan_report(const BLECentralAdvertisement *adv, void *ctx) {
  (void)ctx;
  if (!adv || !adv->connectable) return;
  bool has_pui = false;
  char name[20];
  parse_adv(adv, &has_pui, name);
  bool name_btgw = (strncmp(name, "BTGW", 4) == 0 || strncmp(name, "btgw", 4) == 0);
  if (!has_pui && !name_btgw) return;

  /* Update or insert in scan roster */
  int idx = -1;
  for (uint8_t i = 0; i < s_scan_count; i++) {
    if (memcmp(s_scan[i].addr.bytes, adv->address.bytes, 6) == 0) {
      idx = (int)i;
      break;
    }
  }
  if (idx < 0 && s_scan_count < PUI_SCAN_MAX_BOARDS) {
    idx = (int)s_scan_count++;
  }
  if (idx >= 0) {
    pui_scan_board_t *b = &s_scan[idx];
    b->addr = adv->address;
    b->rssi = adv->rssi;
    b->has_pui_svc = has_pui;
    fmt_mac(adv->address.bytes, b->mac_str);
    if (name[0]) {
      strncpy(b->name, name, sizeof(b->name) - 1);
      b->name[sizeof(b->name) - 1] = '\0';
    } else if (!b->name[0]) {
      snprintf(b->name, sizeof(b->name), "BTGW %02X%02X",
               adv->address.bytes[4], adv->address.bytes[5]);
    }
    if (s_on_state) s_on_state(s_state, s_kind);
  }

  if (s_auto_connect) {
    const pui_settings_t *cfg = pui_cache_settings_get();
    bool match = false;
    if (cfg->has_target_mac) {
      match = (memcmp(cfg->target_mac, adv->address.bytes, 6) == 0);
    } else {
      match = has_pui || name_btgw;
    }
    if (match) {
      s_auto_connect = false;
      ble_central_scan_stop();
      ble_connect_addr(&adv->address, name[0] ? name : "BTGW");
    }
  }
}

static void prv_scan_done(BLECentralScanDoneReason reason, void *ctx) {
  (void)ctx;
  if (s_state == PUI_LINK_SCANNING) {
    if (reason == BLECentralScanDoneBluetoothOff) {
      set_state(PUI_LINK_ERROR, "Bluetooth off");
    } else if (s_scan_count == 0) {
      set_state(PUI_LINK_IDLE, "No BTGW found");
    } else {
      set_state(PUI_LINK_IDLE, "Scan complete");
    }
  }
}

static void prv_connected(const BLECentralConnectionInfo *info, void *ctx) {
  (void)info; (void)ctx;
  set_state(PUI_LINK_OPENING_CH, "Opening PUI ch...");
  BLECentralStatus rc = ble_central_channel_open_with_max_length(
      &PUI_SVC_UUID, &PUI_TO_GW_UUID, &PUI_TO_WATCH_UUID,
      BLE_CENTRAL_MESSAGE_MAX_LENGTH);
  if (rc != BLECentralStatusOk) {
    set_state(PUI_LINK_ERROR, "Ch open failed");
    ble_central_disconnect();
  }
}

static void prv_disconnected(BLECentralDisconnectReason reason, void *ctx) {
  (void)reason; (void)ctx;
  txq_clear();
  s_sub_sent = false;
  if (s_kind == PUI_XPORT_BLE) {
    set_state(PUI_LINK_IDLE, "BLE disconnected");
  }
}

static void prv_ch_opened(void *ctx) {
  (void)ctx;
  send_pipe_v2_handshake();
}

static void prv_ch_sent(BLECentralStatus status, void *ctx) {
  (void)ctx;
  txq_on_done(status == BLECentralStatusOk);
}

static void prv_ch_msg(const uint8_t *data, size_t length, void *ctx) {
  (void)ctx;
  if (!data || length == 0) return;
  handle_incoming_json((const char *)data, length);
}

static void prv_ch_closed(BLECentralChannelClosedReason reason, BLECentralStatus st, void *ctx) {
  (void)reason; (void)st; (void)ctx;
  txq_clear();
  if (s_kind == PUI_XPORT_BLE) {
    set_state(PUI_LINK_ERROR, "PUI channel closed");
  }
}

static void prv_session_free(void *ctx) {
  (void)ctx;
  if (s_kind == PUI_XPORT_BLE && s_state == PUI_LINK_NO_CONSENT) {
    pui_transport_reconnect();
  }
}

static const BLECentralHandlers s_ble_handlers = {
  .scan_report     = prv_scan_report,
  .scan_done       = prv_scan_done,
  .connected       = prv_connected,
  .disconnected    = prv_disconnected,
  .channel_opened  = prv_ch_opened,
  .channel_sent    = prv_ch_sent,
  .channel_message = prv_ch_msg,
  .channel_closed  = prv_ch_closed,
  .session_free    = prv_session_free,
};

/* ---- Scenario 2: AppMessage Handlers ---- */
static void prv_inbox_received(DictionaryIterator *iter, void *ctx) {
  (void)ctx;
  Tuple *t_msg = dict_find(iter, MESSAGE_KEY_PUI_MSG);
  if (t_msg && t_msg->type == TUPLE_CSTRING && t_msg->length > 0) {
    const char *s = t_msg->value->cstring;
    if (s_kind != PUI_XPORT_APPMESSAGE) {
      /* Peer initiated over AppMessage/PPoGATT */
      s_kind = PUI_XPORT_APPMESSAGE;
    }
    if (s_state != PUI_LINK_READY && s_state != PUI_LINK_SUBSCRIBING) {
      set_state(PUI_LINK_READY, "AppMessage");
    }
    handle_incoming_json(s, strlen(s));
  }

  Tuple *t_st = dict_find(iter, MESSAGE_KEY_PUI_STATE);
  if (t_st && t_st->type == TUPLE_CSTRING && t_st->length > 0 &&
      s_kind == PUI_XPORT_APPMESSAGE) {
    const char *st = t_st->value->cstring;
    APP_LOG(APP_LOG_LEVEL_INFO, "PUI_STATE: %s", st);
    if (strcmp(st, "connected") == 0) {
      txq_clear();
      send_pipe_v2_handshake();
    } else if (strcmp(st, "disconnected") == 0) {
      set_state(PUI_LINK_IDLE, "WS disconnected");
    } else {
      set_state(s_state, st);
    }
  }
}

static void prv_inbox_dropped(AppMessageResult reason, void *ctx) {
  (void)reason; (void)ctx;
}

static void prv_outbox_sent(DictionaryIterator *iter, void *ctx) {
  (void)iter; (void)ctx;
  txq_on_done(true);
}

static void prv_outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *ctx) {
  (void)iter; (void)reason; (void)ctx;
  txq_on_done(false);
}

static void ensure_appmsg_open(void) {
  if (s_appmsg_open) return;
  app_message_register_inbox_received(prv_inbox_received);
  app_message_register_inbox_dropped(prv_inbox_dropped);
  app_message_register_outbox_sent(prv_outbox_sent);
  app_message_register_outbox_failed(prv_outbox_failed);
  uint32_t in_max = app_message_inbox_size_maximum();
  uint32_t out_max = app_message_outbox_size_maximum();
  uint32_t in_sz = in_max < 1024 ? in_max : 1024;
  uint32_t out_sz = out_max < 320 ? out_max : 320;
  app_message_open(in_sz, out_sz);
  s_appmsg_open = true;
}

static void start_appmsg_mode(void) {
  if (s_ble_open) {
    ble_central_close();
    s_ble_open = false;
  }
  txq_clear();
  s_kind = PUI_XPORT_APPMESSAGE;
  ensure_appmsg_open();
  set_state(PUI_LINK_CONNECTING, "Waiting PKJS...");
  send_pipe_v2_handshake();
}

static bool start_ble_mode(void) {
  txq_clear();
  s_kind = PUI_XPORT_BLE;
#if PUI_HAS_BLE_CENTRAL
  /* Guard wristla/ble-central jump-table calls: stock PebbleOS < 4.48 lacks
   * those jump-table slots and would fault if invoked directly. */
  WatchInfoVersion fw = watch_info_get_firmware_version();
  if (fw.major < 4 || (fw.major == 4 && fw.minor < 48)) {
    s_ble_supported = false;
    return false;
  }
#endif
  if (!s_ble_open) {
    BLECentralStatus rc = ble_central_open(&s_ble_handlers, NULL);
    if (rc == BLECentralStatusNotSupported) {
      s_ble_supported = false;
      return false;
    }
    if (rc == BLECentralStatusNoConsent) {
      s_ble_supported = true;
      set_state(PUI_LINK_NO_CONSENT, "Allow BLE access");
      return true;
    }
    if (rc != BLECentralStatusOk) {
      set_state(PUI_LINK_ERROR, "BLE busy/error");
      return true;
    }
    s_ble_supported = true;
    s_ble_open = true;
  }
  pui_transport_ble_scan_start(true);
  return true;
}

void pui_transport_init(pui_msg_rx_cb_t on_rx, pui_state_cb_t on_state) {
  s_on_rx = on_rx;
  s_on_state = on_state;
  s_rpc_id = 1;
  txq_clear();
  /* Always keep AppMessage open so Scenario 2B (PPoGATT) or PKJS settings work */
  ensure_appmsg_open();
  pui_transport_reconnect();
}

void pui_transport_deinit(void) {
  if (s_retry_timer) {
    app_timer_cancel(s_retry_timer);
    s_retry_timer = NULL;
  }
  if (s_ble_open) {
    ble_central_close();
    s_ble_open = false;
  }
  if (s_appmsg_open) {
    app_message_deregister_callbacks();
    s_appmsg_open = false;
  }
}

void pui_transport_reconnect(void) {
  const pui_settings_t *cfg = pui_cache_settings_get();
  if (cfg->xport_pref == PUI_XPORT_PREF_APPMESSAGE) {
    start_appmsg_mode();
    return;
  }
  if (start_ble_mode()) {
    return;
  }
  /* Auto-fallback to Scenario 2 AppMessage when BLE Central is unsupported */
  start_appmsg_mode();
}

void pui_transport_set_pref(pui_xport_pref_t pref) {
  pui_settings_t *cfg = pui_cache_settings_mut();
  cfg->xport_pref = (uint8_t)pref;
  pui_cache_settings_save();
  pui_transport_reconnect();
}

void pui_transport_ble_scan_start(bool auto_connect) {
  if (!s_ble_open) {
    if (!start_ble_mode()) {
      start_appmsg_mode();
    }
    return;
  }
  s_scan_count = 0;
  s_auto_connect = auto_connect;
  ble_central_disconnect();
  set_state(PUI_LINK_SCANNING, "Scanning BTGW...");
  BLECentralStatus rc = ble_central_scan_start(SCAN_MS);
  if (rc != BLECentralStatusOk) {
    set_state(PUI_LINK_ERROR, rc == BLECentralStatusBluetoothOff ? "BT off" : "Scan busy");
  }
}

void pui_transport_ble_connect_idx(uint8_t idx) {
  if (idx >= s_scan_count || !s_ble_open) return;
  s_auto_connect = false;
  ble_central_scan_stop();
  ble_connect_addr(&s_scan[idx].addr, s_scan[idx].name);
}

uint32_t pui_transport_next_id(void) {
  return s_rpc_id++;
}

bool pui_transport_send(const char *json, size_t len) {
  if (!json || len == 0 || len >= TX_MSG_MAX) return false;
  if (s_tx_count >= TX_QUEUE_SLOTS) return false;
  uint8_t tail = (uint8_t)((s_tx_head + s_tx_count) % TX_QUEUE_SLOTS);
  memcpy(s_txq[tail].buf, json, len);
  s_txq[tail].buf[len] = '\0';
  s_txq[tail].len = (uint16_t)len;
  s_tx_count++;
  txq_pump();
  return true;
}

pui_xport_kind_t pui_transport_kind(void) { return s_kind; }
pui_link_state_t pui_transport_state(void) { return s_state; }
const char      *pui_transport_detail(void) { return s_detail; }
bool             pui_transport_ble_available(void) { return s_ble_supported || PUI_HAS_BLE_CENTRAL; }

const char *pui_transport_kind_str(void) {
  if (s_kind == PUI_XPORT_BLE) return "BLE Central";
  if (s_kind == PUI_XPORT_APPMESSAGE) return "AppMessage";
  return "None";
}

const char *pui_transport_state_str(void) {
  switch (s_state) {
    case PUI_LINK_SCANNING:    return "SCAN";
    case PUI_LINK_CONNECTING:  return "CONN";
    case PUI_LINK_OPENING_CH:  return "OPEN";
    case PUI_LINK_SUBSCRIBING: return "SYNC";
    case PUI_LINK_READY:       return "LIVE";
    case PUI_LINK_NO_CONSENT:  return "PERM";
    case PUI_LINK_ERROR:       return "ERR";
    default:                   return "IDLE";
  }
}

uint8_t pui_transport_scan_count(void) { return s_scan_count; }
const pui_scan_board_t *pui_transport_scan_item(uint8_t idx) {
  return (idx < s_scan_count) ? &s_scan[idx] : NULL;
}
