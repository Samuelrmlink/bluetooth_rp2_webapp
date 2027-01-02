#include "pui_transport.h"
#include <stdio.h>
#include <stdlib.h>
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

/* Little-endian on-air 128-bit UUID bytes for advertisement matching */
static const uint8_t PUI_SVC_UUID_LE[16] = {
  0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
  0x00, 0x49, 0x55, 0x50, 0x01, 0x00, 0x60, 0xb7
};

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PUI_HOST_TEST)
#define TX_QUEUE_SLOTS 4
#else
#define TX_QUEUE_SLOTS 2
#endif
#define TX_MSG_MAX     PUI_TX_MSG_MAX
#define SCAN_MS        4000
#define CONN_TIMEOUT   5000
#define AM_RX_CAP      1024

typedef struct {
  uint16_t len;
  char     buf[TX_MSG_MAX];
} tx_slot_t;

static struct {
  pui_msg_rx_cb_t  on_rx;
  pui_state_cb_t   on_state;
  AppTimer        *retry_timer;
  AppTimer        *reconn_timer;
  AppTimer        *am_rx_timer;
  char            *am_rx_buf;
  uint32_t         rpc_id;
  uint32_t         sub_rpc_id;
  uint16_t         err_tx;
  uint16_t         err_rx;
  uint16_t         am_rx_len;
  pui_xport_kind_t kind;
  pui_link_state_t state;
  uint8_t          tx_head;
  uint8_t          tx_count;
  uint8_t          tx_retries;
  uint8_t          scan_count;
  uint8_t          ble_fail_count;
  int8_t           am_cfg_mode;
#if PUI_MULTI_BLE_BOARDS
  int8_t           active_board;
  int8_t           switch_target;
  bool             switching;
#endif
  bool             ble_supported;
  bool             ble_open;
  bool             appmsg_open;
  bool             auto_connect;
  bool             sub_sent;
  bool             tx_inflight;
  bool             tx_slot_inflight;
  bool             ctl_inflight;
  bool             has_pending_ctl;
  bool             am_state_pending;
  char             pending_ctl[8];
  char             am_state_buf[12];
  char             detail[12];
  char             last_err[12];
} s_tr;

static tx_slot_t        s_txq[TX_QUEUE_SLOTS];
static pui_scan_board_t *s_scan;

static __attribute__((noinline)) void tr_copy(char *dst, size_t cap, const char *src) {
  if (!dst || cap == 0) return;
  if (!src) { dst[0] = '\0'; return; }
  strncpy(dst, src, cap - 1);
  dst[cap - 1] = '\0';
}

static __attribute__((noinline)) void diag_set_err(uint16_t *ctr, const char *tag) {
  if (ctr && *ctr < 0xFFFFu) (*ctr)++;
  if (tag && tag[0]) tr_copy(s_tr.last_err, sizeof(s_tr.last_err), tag);
}

static __attribute__((noinline)) void set_state(pui_link_state_t st, const char *detail) {
  s_tr.state = st;
  if (detail) tr_copy(s_tr.detail, sizeof(s_tr.detail), detail);
  if (s_tr.on_state) s_tr.on_state(s_tr.state, s_tr.kind);
}

static __attribute__((noinline)) void txq_clear(void) {
  s_tr.tx_head = 0;
  s_tr.tx_count = 0;
  s_tr.tx_slot_inflight = false;
  if (s_tr.kind != PUI_XPORT_APPMESSAGE) {
    s_tr.tx_inflight = false;
    s_tr.ctl_inflight = false;
  }
}

static void txq_pump(void);
static void arm_retry(uint32_t ms);
static void start_appmsg_mode(void);
static void send_pipe_v2_handshake(void);
static void ble_connect_addr(const BLECentralAddress *addr, const char *name, uint8_t flags);
#if PUI_MULTI_BLE_BOARDS
static void ble_connect_saved_now(uint8_t board_idx);
#endif

static bool is_auto_pref(void) {
  return pui_cache_settings_get()->xport_pref == PUI_XPORT_PREF_AUTO;
}

static __attribute__((noinline)) AppMessageResult am_send_kv(uint32_t key, const char *val, bool is_ctl) {
  if (!val || !val[0] || !s_tr.appmsg_open) return APP_MSG_BUSY;
  DictionaryIterator *iter = NULL;
  AppMessageResult res = app_message_outbox_begin(&iter);
  if (res != APP_MSG_OK || !iter) return res;
  dict_write_cstring(iter, key, val);
  s_tr.tx_inflight = true;
  s_tr.tx_slot_inflight = !is_ctl;
  s_tr.ctl_inflight = is_ctl;
  res = app_message_outbox_send();
  if (res != APP_MSG_OK) {
    s_tr.tx_inflight = false;
    s_tr.tx_slot_inflight = false;
    s_tr.ctl_inflight = false;
  }
  return res;
}

bool pui_transport_send_ctl(const char *cmd) {
  if (!cmd || !cmd[0] || !s_tr.appmsg_open) return false;
  if (cmd[0] == 'b') {
    s_tr.has_pending_ctl = false;
    return am_send_kv(MESSAGE_KEY_PUI_CTL, cmd, true) == APP_MSG_OK;
  }
  if (!s_tr.tx_inflight && am_send_kv(MESSAGE_KEY_PUI_CTL, cmd, true) == APP_MSG_OK) {
    return true;
  }
  tr_copy(s_tr.pending_ctl, sizeof(s_tr.pending_ctl), cmd);
  s_tr.has_pending_ctl = true;
  if (!s_tr.tx_inflight) arm_retry(60);
  return true;
}

static void retry_timer_cb(void *ctx) {
  (void)ctx;
  s_tr.retry_timer = NULL;
  txq_pump();
}

static __attribute__((noinline)) void arm_retry(uint32_t ms) {
  if (!s_tr.retry_timer) s_tr.retry_timer = app_timer_register(ms, retry_timer_cb, NULL);
}

static void reconn_timer_cb(void *ctx) {
  (void)ctx;
  s_tr.reconn_timer = NULL;
#if PUI_MULTI_BLE_BOARDS
  if (s_tr.kind == PUI_XPORT_BLE && s_tr.switch_target >= 0) {
    uint8_t next = (uint8_t)s_tr.switch_target;
    s_tr.switch_target = -1;
    ble_connect_saved_now(next);
    return;
  }
#endif
  if (s_tr.kind == PUI_XPORT_APPMESSAGE && s_tr.state == PUI_LINK_SUBSCRIBING) {
    pui_transport_send_ctl("resume");
    send_pipe_v2_handshake();
    return;
  }
  if (s_tr.kind == PUI_XPORT_BLE &&
      (s_tr.state == PUI_LINK_IDLE || s_tr.state == PUI_LINK_ERROR)) {
    if (is_auto_pref() && s_tr.ble_fail_count >= 1u) {
      start_appmsg_mode();
    } else {
      pui_transport_ble_scan_start(true);
    }
  }
}

static __attribute__((noinline)) void arm_reconn(uint32_t ms) {
  if (s_tr.reconn_timer) app_timer_cancel(s_tr.reconn_timer);
  s_tr.reconn_timer = app_timer_register(ms, reconn_timer_cb, NULL);
}

static __attribute__((noinline)) void cancel_reconn(void) {
  if (s_tr.reconn_timer) {
    app_timer_cancel(s_tr.reconn_timer);
    s_tr.reconn_timer = NULL;
  }
}

static __attribute__((noinline)) void txq_pump(void) {
  if (s_tr.tx_inflight) return;

  if (s_tr.has_pending_ctl && s_tr.appmsg_open) {
    char cmd[8];
    tr_copy(cmd, sizeof(cmd), s_tr.pending_ctl);
    s_tr.has_pending_ctl = false;
    if (am_send_kv(MESSAGE_KEY_PUI_CTL, cmd, true) == APP_MSG_OK) return;
    tr_copy(s_tr.pending_ctl, sizeof(s_tr.pending_ctl), cmd);
    s_tr.has_pending_ctl = true;
    arm_retry(120);
    return;
  }

  if (s_tr.tx_count == 0) return;
  tx_slot_t *slot = &s_txq[s_tr.tx_head];

  if (s_tr.kind == PUI_XPORT_BLE) {
    if (s_tr.state != PUI_LINK_SUBSCRIBING && s_tr.state != PUI_LINK_READY) return;
    s_tr.tx_inflight = 1;
    s_tr.tx_slot_inflight = 1;
    BLECentralStatus st = ble_central_channel_send((const uint8_t *)slot->buf, slot->len);
    if (st != BLECentralStatusOk) {
      s_tr.tx_inflight = 0;
      s_tr.tx_slot_inflight = 0;
      if (st == BLECentralStatusBusy) {
        arm_retry(120);
      } else {
        diag_set_err(&s_tr.err_tx, "ble_tx");
        s_tr.tx_head = (uint8_t)((s_tr.tx_head + 1) % TX_QUEUE_SLOTS);
        s_tr.tx_count--;
      }
    }
    return;
  }

  if (s_tr.kind == PUI_XPORT_APPMESSAGE && s_tr.appmsg_open) {
    AppMessageResult res = am_send_kv(MESSAGE_KEY_PUI_MSG, slot->buf, false);
    if (res != APP_MSG_OK) {
      if (res != APP_MSG_BUSY) diag_set_err(&s_tr.err_tx, "am_tx");
      arm_retry(200);
    }
  }
}

static void txq_on_done(void) {
  s_tr.tx_inflight = false;
  if (s_tr.ctl_inflight) {
    s_tr.ctl_inflight = false;
    txq_pump();
    return;
  }
  if (s_tr.tx_slot_inflight) {
    s_tr.tx_slot_inflight = false;
    if (s_tr.tx_count > 0) {
      s_tr.tx_head = (uint8_t)((s_tr.tx_head + 1) % TX_QUEUE_SLOTS);
      s_tr.tx_count--;
    }
  }
  txq_pump();
}

static __attribute__((noinline)) void send_pipe_v2_handshake(void) {
  s_tr.sub_sent = true;
  s_tr.sub_rpc_id = pui_transport_next_id();
  char buf[TX_MSG_MAX];
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PUI_HOST_TEST)
  int n = snprintf(buf, sizeof(buf),
                   "{\"id\":%lu,\"op\":\"sys.sub\",\"params\":{"
                   "\"mode\":\"replace\",\"core\":[],"
                   "\"pex\":{\"pebble_ui\":[\"pui.patch\",\"pui.tree\",\"pui.replace\",\"pui.modal\",\"pui.toast\",\"pui.vibe\"]},"
                   "\"min_interval_ms\":1000,\"burst\":4}}",
                   (unsigned long)s_tr.sub_rpc_id);
#else
  int n = snprintf(buf, sizeof(buf),
                   "{\"id\":%lu,\"op\":\"sys.sub\",\"params\":{"
                   "\"mode\":\"replace\",\"core\":[],"
                   "\"pex\":{\"pebble_ui\":[\"pui.patch\",\"pui.tree\",\"pui.replace\",\"pui.modal\",\"pui.toast\",\"pui.vibe\"]},"
                   "\"ms\":1000,\"b\":4}}",
                   (unsigned long)s_tr.sub_rpc_id);
#endif
  set_state(PUI_LINK_SUBSCRIBING, "Syncing");
  if (n > 0 && (size_t)n < sizeof(buf)) pui_transport_send(buf, (size_t)n);
  if (s_tr.kind == PUI_XPORT_APPMESSAGE) arm_reconn(3500);
}

static void handle_incoming_json(const char *json, size_t len) {
  if (!json || len < 2 || json[0] != '{') {
    diag_set_err(&s_tr.err_rx, s_tr.kind == PUI_XPORT_BLE ? "ble_rx" : "am_rx");
    return;
  }
  /* Detect sys.sub reply to transition SUBSCRIBING -> READY */
  if (s_tr.state == PUI_LINK_SUBSCRIBING && s_tr.sub_sent) {
    uint32_t rid = 0;
    if (pui_json_get_uint(json, len, "id", &rid) &&
        (rid == s_tr.sub_rpc_id || s_tr.kind == PUI_XPORT_APPMESSAGE)) {
      cancel_reconn();
      if (s_tr.kind == PUI_XPORT_BLE) {
        s_tr.ble_fail_count = 0;
#if PUI_MULTI_BLE_BOARDS
        s_tr.switching = false;
#endif
      }
      set_state(PUI_LINK_READY,
                s_tr.kind == PUI_XPORT_BLE ? "BLE" : "PKJS");
    }
  }
  if (s_tr.on_rx) s_tr.on_rx(json, len);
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
        if (memcmp(val + off, PUI_SVC_UUID_LE, 16) == 0) *has_pui = true;
      }
    } else if ((ad_type == 0x08 || ad_type == 0x09) && vlen > 0) {
      size_t n = vlen < 19 ? vlen : 19;
      memcpy(name, val, n);
      name[n] = '\0';
    }
    i += (size_t)flen + 1;
  }
}

static void ble_connect_addr(const BLECentralAddress *addr, const char *name, uint8_t flags) {
  txq_clear();
  s_tr.sub_sent = false;
#if PUI_MULTI_BLE_BOARDS
  int8_t bidx = pui_cache_board_upsert(addr->bytes, addr->type, name, NULL, flags, 0u);
  if (bidx >= 0) s_tr.active_board = bidx;
#else
  (void)flags;
  pui_settings_t *st = pui_cache_settings_mut();
  memcpy(st->target_mac, addr->bytes, 6);
  st->target_addr_type = addr->type;
  st->has_target_mac = 1;
  if (name && name[0]) tr_copy(st->target_name, sizeof(st->target_name), name);
  pui_cache_settings_save();
#endif

  set_state(PUI_LINK_CONNECTING, name && name[0] ? name : "Conn");
  if (ble_central_connect(addr, CONN_TIMEOUT) != BLECentralStatusOk) {
#if PUI_MULTI_BLE_BOARDS
    if (s_tr.switching) {
      s_tr.switching = false;
      set_state(PUI_LINK_ERROR, "Board off");
      return;
    }
#endif
    if (is_auto_pref()) {
      s_tr.ble_fail_count++;
      start_appmsg_mode();
    } else {
      set_state(PUI_LINK_ERROR, "Conn err");
    }
  }
}

#if PUI_MULTI_BLE_BOARDS
static void ble_connect_saved_now(uint8_t board_idx) {
  const pui_board_list_t *bl = pui_cache_boards_get();
  if (board_idx >= bl->count || !s_tr.ble_open) {
    s_tr.switching = false;
    return;
  }
  const pui_saved_board_t *b = &bl->items[board_idx];
  BLECentralAddress addr;
  memset(&addr, 0, sizeof(addr));
  memcpy(addr.bytes, b->mac, 6);
  addr.type = b->addr_type;
  s_tr.active_board = (int8_t)board_idx;
  pui_cache_board_set_active(board_idx);
  ble_connect_addr(&addr, b->name, b->flags);
}
#endif

static void prv_scan_report(const BLECentralAdvertisement *adv, void *ctx) {
  (void)ctx;
  if (!adv || !adv->connectable) return;
  bool has_pui = false;
  char name[20];
  parse_adv(adv, &has_pui, name);
  bool name_btgw = (strncmp(name, "BTGW", 4) == 0 || strncmp(name, "btgw", 4) == 0);
  if (!has_pui && !name_btgw) return;

  int idx = -1;
  if (s_scan) {
    for (uint8_t i = 0; i < s_tr.scan_count; i++) {
      if (memcmp(s_scan[i].addr.bytes, adv->address.bytes, 6) == 0) {
        idx = (int)i;
        break;
      }
    }
    if (idx < 0 && s_tr.scan_count < PUI_SCAN_MAX_BOARDS) {
      idx = (int)s_tr.scan_count++;
    }
    if (idx >= 0) {
      pui_scan_board_t *b = &s_scan[idx];
      b->addr = adv->address;
      b->rssi = adv->rssi;
      b->has_pui_svc = has_pui;
      if (name[0]) {
        tr_copy(b->name, sizeof(b->name), name);
      } else if (!b->name[0]) {
        snprintf(b->name, sizeof(b->name), "BTGW %02X%02X",
                 adv->address.bytes[4], adv->address.bytes[5]);
      }
      if (s_tr.on_state) s_tr.on_state(s_tr.state, s_tr.kind);
    }
  }

  if (s_tr.auto_connect) {
#if PUI_MULTI_BLE_BOARDS
    const pui_board_list_t *bl = pui_cache_boards_get();
    bool match = false;
    if (bl->count == 0) {
      match = (has_pui || name_btgw);
    } else {
      uint8_t ai = bl->active_idx < bl->count ? bl->active_idx : 0;
      match = (memcmp(bl->items[ai].mac, adv->address.bytes, 6) == 0);
    }
#else
    const pui_settings_t *cfg = pui_cache_settings_get();
    bool match = cfg->has_target_mac
        ? (memcmp(cfg->target_mac, adv->address.bytes, 6) == 0)
        : (has_pui || name_btgw);
#endif
    if (match) {
      s_tr.auto_connect = false;
      ble_central_scan_stop();
      ble_connect_addr(&adv->address, name[0] ? name : "BTGW",
                       has_pui ? PUI_BOARD_FLAG_PUI_SVC : 0u);
    }
  }
}

static void prv_scan_done(BLECentralScanDoneReason reason, void *ctx) {
  (void)ctx;
  if (s_tr.state == PUI_LINK_SCANNING) {
#if PUI_MULTI_BLE_BOARDS
    if (s_tr.auto_connect && s_scan && s_tr.scan_count > 0) {
      /* Active board wasn't seen; fall back to strongest-RSSI saved board seen in scan */
      int best_scan = -1;
      int8_t best_rssi = -128;
      for (uint8_t i = 0; i < s_tr.scan_count; i++) {
        if (pui_cache_board_find_mac(s_scan[i].addr.bytes) >= 0 &&
            (best_scan < 0 || s_scan[i].rssi > best_rssi)) {
          best_scan = (int)i;
          best_rssi = s_scan[i].rssi;
        }
      }
      if (best_scan >= 0) {
        s_tr.auto_connect = false;
        ble_connect_addr(&s_scan[best_scan].addr, s_scan[best_scan].name,
                         s_scan[best_scan].has_pui_svc ? PUI_BOARD_FLAG_PUI_SVC : 0u);
        return;
      }
    }
#endif
    if (is_auto_pref() && s_tr.auto_connect) {
      /* Fast 4 s scan found no matching BTGW (or BT off) -> automatic failover to PKJS VPN */
      s_tr.auto_connect = false;
      start_appmsg_mode();
      return;
    }
    if (reason == BLECentralScanDoneBluetoothOff) {
      set_state(PUI_LINK_ERROR, "BT off");
    } else {
      set_state(PUI_LINK_IDLE, s_tr.scan_count ? "Scan done" : "No BTGW");
    }
  }
}

static void prv_connected(const BLECentralConnectionInfo *info, void *ctx) {
  (void)info; (void)ctx;
  cancel_reconn();
  set_state(PUI_LINK_OPENING_CH, "Opening");
  Uuid to_gw = PUI_SVC_UUID, to_w = PUI_SVC_UUID;
  to_gw.byte3 = 0x02;
  to_w.byte3 = 0x03;
  if (ble_central_channel_open_with_max_length(
        &PUI_SVC_UUID, &to_gw, &to_w,
        BLE_CENTRAL_MESSAGE_MAX_LENGTH) != BLECentralStatusOk) {
    ble_central_disconnect();
    if (is_auto_pref()) {
      s_tr.ble_fail_count++;
      start_appmsg_mode();
    } else {
      set_state(PUI_LINK_ERROR, "Ch err");
    }
  }
}

static void ble_handle_drop(bool local, pui_link_state_t st, const char *local_msg) {
  if (s_tr.kind != PUI_XPORT_BLE) return;
#if PUI_MULTI_BLE_BOARDS
  if (s_tr.switch_target >= 0) {
    cancel_reconn();
    uint8_t next = (uint8_t)s_tr.switch_target;
    s_tr.switch_target = -1;
    ble_connect_saved_now(next);
    return;
  }
  if (s_tr.switching && !local) {
    s_tr.switching = false;
    set_state(PUI_LINK_ERROR, "Board off");
    return;
  }
#endif
  if (local) {
    set_state(st, local_msg);
    return;
  }
  if (is_auto_pref()) {
    if (s_tr.ble_fail_count >= 1u) {
      start_appmsg_mode();
      return;
    }
    s_tr.ble_fail_count++;
    set_state(st, "Retry");
    arm_reconn(1500);
    return;
  }
  set_state(st, "Reconn");
  arm_reconn(2500);
}

static void prv_disconnected(BLECentralDisconnectReason reason, void *ctx) {
  (void)ctx;
  txq_clear();
  s_tr.sub_sent = false;
  if (reason != BLECentralDisconnectReasonLocal) diag_set_err(NULL, "ble_disc");
  ble_handle_drop(reason == BLECentralDisconnectReasonLocal, PUI_LINK_IDLE, "BLE disc");
}

static void prv_ch_opened(void *ctx) {
  (void)ctx;
  send_pipe_v2_handshake();
}

static void prv_ch_sent(BLECentralStatus status, void *ctx) {
  (void)ctx;
  if (status != BLECentralStatusOk) diag_set_err(&s_tr.err_tx, "ble_tx");
  txq_on_done();
}

static void prv_ch_msg(const uint8_t *data, size_t length, void *ctx) {
  (void)ctx;
  if (!data || length == 0) {
    diag_set_err(&s_tr.err_rx, "ble_rx");
    return;
  }
  if (length >= BLE_CENTRAL_MESSAGE_MAX_LENGTH) diag_set_err(&s_tr.err_rx, "ble_ovf");
  handle_incoming_json((const char *)data, length);
}

static void prv_ch_closed(BLECentralChannelClosedReason reason, BLECentralStatus st, void *ctx) {
  (void)st; (void)ctx;
  txq_clear();
  if (reason == BLECentralChannelClosedTooLong) {
    diag_set_err(&s_tr.err_rx, "ble_ovf");
  } else if (reason == BLECentralChannelClosedSendFailed) {
    diag_set_err(&s_tr.err_tx, "ble_tx");
  } else if (reason != BLECentralChannelClosedLocal) {
    diag_set_err(&s_tr.err_rx, "ble_cls");
  }
  if (reason != BLECentralChannelClosedLocal) ble_central_disconnect();
  ble_handle_drop(reason == BLECentralChannelClosedLocal, PUI_LINK_ERROR, "Ch cls");
}

static void prv_events_lost(uint32_t count, void *ctx) {
  (void)ctx;
  uint32_t n = (uint32_t)s_tr.err_rx + (count ? count : 1u);
  s_tr.err_rx = (uint16_t)(n > 0xFFFFu ? 0xFFFFu : n);
  diag_set_err(NULL, "ble_ovf");
}

static void prv_session_free(void *ctx) {
  (void)ctx;
  if (s_tr.kind == PUI_XPORT_BLE && s_tr.state == PUI_LINK_NO_CONSENT) {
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
  .events_lost     = prv_events_lost,
  .session_free    = prv_session_free,
};

/* ---- Scenario 2: AppMessage Handlers (Deferred onto 1 ms AppTimer for stack safety) ---- */
static void am_rx_free(void) {
  if (s_tr.am_rx_buf) {
    free(s_tr.am_rx_buf);
    s_tr.am_rx_buf = NULL;
    s_tr.am_rx_len = 0;
  }
}

static void prv_am_deferred_cb(void *ctx) {
  (void)ctx;
  s_tr.am_rx_timer = NULL;

  if (s_tr.am_cfg_mode >= 0) {
    pui_xport_pref_t pref = (pui_xport_pref_t)s_tr.am_cfg_mode;
    s_tr.am_cfg_mode = -1;
    pui_transport_set_pref(pref);
  }

  if (s_tr.kind == PUI_XPORT_BLE) {
    if (s_tr.am_rx_buf || s_tr.am_state_pending) {
      am_rx_free();
      s_tr.am_state_pending = false;
      pui_transport_send_ctl("pause");
    }
    return;
  }

  if (s_tr.am_state_pending) {
    s_tr.am_state_pending = false;
    const char *st = s_tr.am_state_buf;
    if (st[0] == 'c') {
      if (s_tr.state != PUI_LINK_READY && !(s_tr.state == PUI_LINK_SUBSCRIBING && s_tr.sub_sent)) {
        txq_clear();
        send_pipe_v2_handshake();
      }
    } else {
      set_state(st[0] == 'd' ? PUI_LINK_IDLE : s_tr.state,
                st[0] == 'd' ? "VPN off" : st);
    }
  }

  if (s_tr.am_rx_buf) {
    char *buf = s_tr.am_rx_buf;
    uint16_t len = s_tr.am_rx_len;
    s_tr.am_rx_buf = NULL;
    s_tr.am_rx_len = 0;
    s_tr.kind = PUI_XPORT_APPMESSAGE;
    if (s_tr.state != PUI_LINK_READY && s_tr.state != PUI_LINK_SUBSCRIBING) {
      set_state(PUI_LINK_READY, "PKJS");
    }
    handle_incoming_json(buf, len);
    free(buf);
  }
}

static void prv_inbox_received(DictionaryIterator *iter, void *ctx) {
  (void)ctx;
  bool sched = false;

  Tuple *t = dict_find(iter, MESSAGE_KEY_PUI_CFG_MODE);
  if (t && t->type == TUPLE_CSTRING && t->length > 0) {
    const char *m = t->value->cstring;
    int8_t nm = (m[0] == 'a' && m[1] == 'u') ? 0 : (m[0] == 'b' ? 1 : (m[0] == 'p' || m[0] == 'a' ? 2 : -1));
    if (nm >= 0) { s_tr.am_cfg_mode = nm; sched = true; }
  }

  t = dict_find(iter, MESSAGE_KEY_PUI_STATE);
  if (t && t->type == TUPLE_CSTRING && t->length > 0) {
    tr_copy(s_tr.am_state_buf, sizeof(s_tr.am_state_buf), t->value->cstring);
    s_tr.am_state_pending = true;
    sched = true;
  }

  t = dict_find(iter, MESSAGE_KEY_PUI_MSG);
  if (t && t->type == TUPLE_CSTRING && t->length > 0) {
    const char *s = t->value->cstring;
    size_t slen = strlen(s);
    if (slen >= AM_RX_CAP) slen = AM_RX_CAP - 1;
    am_rx_free();
    s_tr.am_rx_buf = (char *)malloc(slen + 1);
    if (s_tr.am_rx_buf) {
      memcpy(s_tr.am_rx_buf, s, slen);
      s_tr.am_rx_buf[slen] = '\0';
      s_tr.am_rx_len = (uint16_t)slen;
      sched = true;
    } else {
      diag_set_err(&s_tr.err_rx, "am_oom");
    }
  }

  if (sched && !s_tr.am_rx_timer) {
    s_tr.am_rx_timer = app_timer_register(1, prv_am_deferred_cb, NULL);
  }
}

static void prv_inbox_dropped(AppMessageResult reason, void *ctx) {
  (void)reason; (void)ctx;
  diag_set_err(&s_tr.err_rx, "am_drop");
}

static void prv_outbox_sent(DictionaryIterator *iter, void *ctx) {
  (void)iter; (void)ctx;
  s_tr.tx_retries = 0;
  txq_on_done();
}

static void prv_outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *ctx) {
  (void)iter; (void)reason; (void)ctx;
  diag_set_err(&s_tr.err_tx, "am_tx");
  if (s_tr.tx_slot_inflight && !s_tr.ctl_inflight && s_tr.tx_retries < 2u) {
    s_tr.tx_retries++;
    s_tr.tx_inflight = false;
    s_tr.tx_slot_inflight = false;
    arm_retry(200);
    return;
  }
  s_tr.tx_retries = 0;
  txq_on_done();
}

static void ensure_appmsg_open(void) {
  if (s_tr.appmsg_open) return;
  app_message_register_inbox_received(prv_inbox_received);
  app_message_register_inbox_dropped(prv_inbox_dropped);
  app_message_register_outbox_sent(prv_outbox_sent);
  app_message_register_outbox_failed(prv_outbox_failed);
  uint32_t in_max = app_message_inbox_size_maximum();
  uint32_t out_max = app_message_outbox_size_maximum();
  app_message_open(in_max < 1024 ? in_max : 1024, out_max < 320 ? out_max : 320);
  s_tr.appmsg_open = true;
}

static void start_appmsg_mode(void) {
  cancel_reconn();
#if PUI_MULTI_BLE_BOARDS
  s_tr.switch_target = -1;
  s_tr.switching = false;
#endif
  if (s_tr.ble_open) {
    ble_central_close();
    s_tr.ble_open = false;
  }
  if (s_scan) { free(s_scan); s_scan = NULL; }
  s_tr.scan_count = 0;
  txq_clear();
  s_tr.kind = PUI_XPORT_APPMESSAGE;
  s_tr.sub_sent = false;
  ensure_appmsg_open();
  pui_transport_send_ctl("resume");
  send_pipe_v2_handshake();
}

static bool start_ble_mode(void) {
  txq_clear();
  s_tr.kind = PUI_XPORT_BLE;
  pui_transport_send_ctl("pause");
#if PUI_HAS_BLE_CENTRAL
  WatchInfoVersion fw = watch_info_get_firmware_version();
  if (fw.major < 4 || (fw.major == 4 && fw.minor < 48)) {
    s_tr.ble_supported = false;
    return false;
  }
#endif
  if (!s_tr.ble_open) {
    BLECentralStatus rc = ble_central_open(&s_ble_handlers, NULL);
    if (rc == BLECentralStatusNotSupported) {
      s_tr.ble_supported = false;
      return false;
    }
    if (rc == BLECentralStatusNoConsent) {
      s_tr.ble_supported = true;
      set_state(PUI_LINK_NO_CONSENT, "Allow BLE");
      return true;
    }
    if (rc != BLECentralStatusOk) {
      if (is_auto_pref()) return false;
      set_state(PUI_LINK_ERROR, "BLE err");
      return true;
    }
    s_tr.ble_supported = true;
    s_tr.ble_open = true;
  }
  pui_transport_ble_scan_start(true);
  return true;
}

void pui_transport_init(pui_msg_rx_cb_t on_rx, pui_state_cb_t on_state) {
  memset(&s_tr, 0, sizeof(s_tr));
  s_tr.on_rx = on_rx;
  s_tr.on_state = on_state;
  s_tr.rpc_id = 1;
  s_tr.am_cfg_mode = -1;
#if PUI_MULTI_BLE_BOARDS
  const pui_board_list_t *bl = pui_cache_boards_get();
  s_tr.active_board = bl->count ? (int8_t)(bl->active_idx < bl->count ? bl->active_idx : 0) : -1;
  s_tr.switch_target = -1;
#endif
  ensure_appmsg_open();
  pui_transport_reconnect();
}

void pui_transport_deinit(void) {
  cancel_reconn();
  if (s_tr.retry_timer) {
    app_timer_cancel(s_tr.retry_timer);
    s_tr.retry_timer = NULL;
  }
  if (s_tr.am_rx_timer) {
    app_timer_cancel(s_tr.am_rx_timer);
    s_tr.am_rx_timer = NULL;
  }
  am_rx_free();
  if (s_scan) { free(s_scan); s_scan = NULL; }
  if (s_tr.ble_open) {
    ble_central_close();
    s_tr.ble_open = false;
  }
  if (s_tr.appmsg_open) {
    app_message_deregister_callbacks();
    s_tr.appmsg_open = false;
  }
}

void pui_transport_reconnect(void) {
  cancel_reconn();
  s_tr.ble_fail_count = 0;
  if (pui_cache_settings_get()->xport_pref == PUI_XPORT_PREF_APPMESSAGE) {
    if (s_tr.kind == PUI_XPORT_APPMESSAGE) {
      pui_transport_send_ctl("retry");
      if (s_tr.state != PUI_LINK_READY) {
        set_state(PUI_LINK_CONNECTING, "Retry");
      }
      return;
    }
    start_appmsg_mode();
    return;
  }
  if (!start_ble_mode()) {
    start_appmsg_mode();
  }
}

void pui_transport_set_pref(pui_xport_pref_t pref) {
  pui_cache_settings_mut()->xport_pref = (uint8_t)pref;
  pui_cache_settings_save();
  pui_transport_reconnect();
}

void pui_transport_ble_scan_start(bool auto_connect) {
  pui_transport_send_ctl("pause");
  if (!s_tr.ble_open) {
    if (!start_ble_mode()) start_appmsg_mode();
    return;
  }
  if (!s_scan) s_scan = (pui_scan_board_t *)calloc(PUI_SCAN_MAX_BOARDS, sizeof(*s_scan));
  s_tr.scan_count = 0;
  s_tr.auto_connect = auto_connect;
  ble_central_disconnect();
  set_state(PUI_LINK_SCANNING, "Scanning");
  BLECentralStatus rc = ble_central_scan_start(SCAN_MS);
  if (rc != BLECentralStatusOk) {
    if (is_auto_pref() && auto_connect) {
      start_appmsg_mode();
      return;
    }
    set_state(PUI_LINK_ERROR, rc == BLECentralStatusBluetoothOff ? "BT off" : "Scan busy");
  }
}

void pui_transport_ble_connect_idx(uint8_t idx) {
  if (!s_scan || idx >= s_tr.scan_count || !s_tr.ble_open) return;
  s_tr.auto_connect = false;
#if PUI_MULTI_BLE_BOARDS
  s_tr.switching = true;
  s_tr.switch_target = -1;
#endif
  ble_central_scan_stop();
  ble_connect_addr(&s_scan[idx].addr, s_scan[idx].name,
                   s_scan[idx].has_pui_svc ? PUI_BOARD_FLAG_PUI_SVC : 0u);
}

#if PUI_MULTI_BLE_BOARDS
int8_t pui_transport_ble_active_board(void) {
  if (s_tr.kind != PUI_XPORT_BLE) return -1;
  const pui_board_list_t *bl = pui_cache_boards_get();
  if (s_tr.active_board < 0 || s_tr.active_board >= (int8_t)bl->count) return -1;
  return s_tr.active_board;
}

bool pui_transport_ble_connect_board(uint8_t board_idx) {
  const pui_board_list_t *bl = pui_cache_boards_get();
  if (board_idx >= bl->count) return false;
  if (s_tr.kind == PUI_XPORT_BLE && s_tr.state == PUI_LINK_READY &&
      s_tr.active_board == (int8_t)board_idx) {
    return true;
  }
  cancel_reconn();
  s_tr.auto_connect = false;
  s_tr.switching = true;
  s_tr.switch_target = -1;
  if (!s_tr.ble_open) {
    txq_clear();
    s_tr.kind = PUI_XPORT_BLE;
    pui_transport_send_ctl("pause");
    BLECentralStatus rc = ble_central_open(&s_ble_handlers, NULL);
    if (rc != BLECentralStatusOk) {
      s_tr.switching = false;
      set_state(rc == BLECentralStatusNoConsent ? PUI_LINK_NO_CONSENT : PUI_LINK_ERROR,
                rc == BLECentralStatusNoConsent ? "Allow BLE" : "BLE err");
      return false;
    }
    s_tr.ble_supported = true;
    s_tr.ble_open = true;
  }
  if (s_tr.state == PUI_LINK_SCANNING) {
    ble_central_scan_stop();
    ble_connect_saved_now(board_idx);
    return true;
  }
  if (s_tr.state == PUI_LINK_READY || s_tr.state == PUI_LINK_CONNECTING ||
      s_tr.state == PUI_LINK_OPENING_CH || s_tr.state == PUI_LINK_SUBSCRIBING) {
    s_tr.switch_target = (int8_t)board_idx;
    s_tr.active_board = (int8_t)board_idx;
    pui_cache_board_set_active(board_idx);
    txq_clear();
    s_tr.sub_sent = false;
    set_state(PUI_LINK_CONNECTING, bl->items[board_idx].tag);
    ble_central_channel_close();
    ble_central_disconnect();
    arm_reconn(150);
    return true;
  }
  ble_connect_saved_now(board_idx);
  return true;
}

bool pui_transport_ble_remove_board(uint8_t board_idx) {
  bool was_active = (s_tr.kind == PUI_XPORT_BLE && s_tr.active_board == (int8_t)board_idx);
  if (!pui_cache_board_remove(board_idx)) return false;
  if (s_tr.switch_target == (int8_t)board_idx) {
    s_tr.switch_target = -1;
    s_tr.switching = false;
  } else if (s_tr.switch_target > (int8_t)board_idx) {
    s_tr.switch_target--;
  }
  const pui_board_list_t *bl = pui_cache_boards_get();
  if (was_active) {
    s_tr.active_board = bl->count ? (int8_t)bl->active_idx : -1;
    if (s_tr.ble_open) {
      ble_central_channel_close();
      ble_central_disconnect();
    }
  } else if (s_tr.active_board > (int8_t)board_idx) {
    s_tr.active_board--;
  }
  return true;
}
#endif

uint32_t pui_transport_next_id(void) {
  return s_tr.rpc_id++;
}

bool pui_transport_send(const char *json, size_t len) {
  if (!json || len == 0 || len >= TX_MSG_MAX) {
    diag_set_err(&s_tr.err_tx, "tx_ovf");
    return false;
  }
  if (s_tr.tx_count >= TX_QUEUE_SLOTS) {
    diag_set_err(&s_tr.err_tx, s_tr.kind == PUI_XPORT_BLE ? "ble_tx_err" : "am_drop");
    return false;
  }
  uint8_t tail = (uint8_t)((s_tr.tx_head + s_tr.tx_count) % TX_QUEUE_SLOTS);
  memcpy(s_txq[tail].buf, json, len);
  s_txq[tail].buf[len] = '\0';
  s_txq[tail].len = (uint16_t)len;
  s_tr.tx_count++;
  txq_pump();
  return true;
}

pui_xport_kind_t pui_transport_kind(void) { return s_tr.kind; }
pui_link_state_t pui_transport_state(void) { return s_tr.state; }
const char      *pui_transport_detail(void) { return s_tr.detail; }
bool             pui_transport_ble_available(void) { return s_tr.ble_supported || PUI_HAS_BLE_CENTRAL; }

const char *pui_transport_kind_str(void) {
  return (s_tr.kind == PUI_XPORT_BLE) ? "BLE Central"
       : (s_tr.kind == PUI_XPORT_APPMESSAGE ? "AppMessage" : "None");
}

const char *pui_transport_state_str(void) {
  static const char k_st[8][5] = {
    "IDLE", "SCAN", "CONN", "OPEN", "SYNC", "LIVE", "PERM", "ERR"
  };
  return k_st[(unsigned)s_tr.state < 8u ? (unsigned)s_tr.state : 0u];
}

uint8_t                 pui_transport_scan_count(void) { return s_scan ? s_tr.scan_count : 0; }
const pui_scan_board_t *pui_transport_scan_item(uint8_t idx) {
  return (s_scan && idx < s_tr.scan_count) ? &s_scan[idx] : NULL;
}

void pui_transport_get_diag(uint16_t *err_tx, uint16_t *err_rx,
                            char *last_err, size_t cap,
                            const char **mode_str) {
  if (err_tx) *err_tx = s_tr.err_tx;
  if (err_rx) *err_rx = s_tr.err_rx;
  if (last_err && cap > 0) tr_copy(last_err, cap, s_tr.last_err);
  if (mode_str) *mode_str = (s_tr.kind == PUI_XPORT_BLE) ? "ble" : "am";
}
