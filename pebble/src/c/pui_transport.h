#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef PUI_HOST_TEST
#include "sdk_compat/wristla_compat.h"
#endif
#include "pui_cache.h"

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PUI_HOST_TEST)
#define PUI_SCAN_MAX_BOARDS 8
#define PUI_TX_MSG_MAX      256
#else
#define PUI_SCAN_MAX_BOARDS 4
#define PUI_TX_MSG_MAX      184
#endif

typedef enum {
  PUI_XPORT_NONE       = 0,
  PUI_XPORT_BLE        = 1, /* Scenario 1: Pebble BLE Central -> BTGW Peripheral */
  PUI_XPORT_APPMESSAGE = 2, /* Scenario 2: Pebble Peripheral -> AppMessage (PKJS / PPoGATT) */
} pui_xport_kind_t;

typedef enum {
  PUI_LINK_IDLE = 0,
  PUI_LINK_SCANNING,
  PUI_LINK_CONNECTING,
  PUI_LINK_OPENING_CH,
  PUI_LINK_SUBSCRIBING,
  PUI_LINK_READY,
  PUI_LINK_NO_CONSENT,
  PUI_LINK_ERROR,
} pui_link_state_t;

typedef struct {
  BLECentralAddress addr;
  int8_t            rssi;
  bool              has_pui_svc;
  char              name[20];
} pui_scan_board_t;

typedef void (*pui_msg_rx_cb_t)(const char *json, size_t len);
typedef void (*pui_state_cb_t)(pui_link_state_t state, pui_xport_kind_t kind);

void pui_transport_init(pui_msg_rx_cb_t on_rx, pui_state_cb_t on_state);
void pui_transport_deinit(void);

pui_xport_kind_t pui_transport_kind(void);
pui_link_state_t pui_transport_state(void);
const char      *pui_transport_state_str(void);
const char      *pui_transport_detail(void);
const char      *pui_transport_kind_str(void);
bool             pui_transport_ble_available(void);

uint32_t pui_transport_next_id(void);
bool     pui_transport_send(const char *json, size_t len);
bool     pui_transport_send_ctl(const char *cmd);

/* Mode / BLE Controls */
void pui_transport_set_pref(pui_xport_pref_t pref);
void pui_transport_reconnect(void);
void pui_transport_ble_scan_start(bool auto_connect);
void pui_transport_ble_connect_idx(uint8_t idx);
#if PUI_MULTI_BLE_BOARDS
int8_t pui_transport_ble_active_board(void);
bool   pui_transport_ble_connect_board(uint8_t board_idx);
bool   pui_transport_ble_remove_board(uint8_t board_idx);
#endif

uint8_t                 pui_transport_scan_count(void);
const pui_scan_board_t *pui_transport_scan_item(uint8_t idx);

/* Lightweight Diagnostics */
void pui_transport_get_diag(uint16_t *err_tx, uint16_t *err_rx,
                            char *last_err, size_t cap,
                            const char **mode_str);
