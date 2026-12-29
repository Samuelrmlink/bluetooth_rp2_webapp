/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pebble.h>

#define BLE_CENTRAL_ADDRESS_LENGTH 6
#define BLE_CENTRAL_ADVERTISEMENT_MAX_LENGTH 31
#define BLE_CENTRAL_VALUE_MAX_LENGTH 246
#define BLE_CENTRAL_MESSAGE_MAX_LENGTH 1024
#define BLE_CENTRAL_DISCOVER_MAX_CHARACTERISTICS 4

typedef enum {
  BLECentralStatusOk = 0,
  BLECentralStatusInvalidArgs = 1,
  BLECentralStatusNotSupported = 2,
  BLECentralStatusNotOpen = 3,
  BLECentralStatusBusy = 4,
  BLECentralStatusNotAllowed = 5,
  BLECentralStatusNoBudget = 6,
  BLECentralStatusNoMemory = 7,
  BLECentralStatusBluetoothOff = 8,
  BLECentralStatusNotConnected = 9,
  BLECentralStatusNotActive = 10,
  BLECentralStatusNotFound = 11,
  BLECentralStatusNotPermitted = 12,
  BLECentralStatusTooLong = 13,
  BLECentralStatusRejected = 14,
  BLECentralStatusSecurityRequired = 15,
  BLECentralStatusTimeout = 16,
  BLECentralStatusCanceled = 17,
  BLECentralStatusFailed = 18,
  BLECentralStatusLowBattery = 19,
  BLECentralStatusNoConsent = 20,
} BLECentralStatus;

typedef enum {
  BLECentralAddressTypePublic = 0,
  BLECentralAddressTypeRandom = 1,
} BLECentralAddressType;

typedef struct {
  uint8_t bytes[BLE_CENTRAL_ADDRESS_LENGTH];
  uint8_t type;
} BLECentralAddress;

typedef struct {
  BLECentralAddress address;
  int8_t rssi;
  bool connectable;
  uint8_t length;
  uint8_t data[BLE_CENTRAL_ADVERTISEMENT_MAX_LENGTH];
} BLECentralAdvertisement;

typedef enum {
  BLECentralScanDoneTimeout = 0,
  BLECentralScanDoneStopped = 1,
  BLECentralScanDoneBluetoothOff = 2,
  BLECentralScanDoneInterrupted = 3,
} BLECentralScanDoneReason;

typedef struct {
  uint32_t interval_us;
  uint32_t supervision_timeout_ms;
  uint16_t latency;
  uint16_t mtu;
} BLECentralConnectionInfo;

typedef enum {
  BLECentralDisconnectReasonLocal = 0,
  BLECentralDisconnectReasonRemote = 1,
  BLECentralDisconnectReasonLost = 2,
  BLECentralDisconnectReasonConnectTimeout = 3,
  BLECentralDisconnectReasonConnectFailed = 4,
  BLECentralDisconnectReasonBluetoothOff = 5,
  BLECentralDisconnectReasonInterrupted = 6,
  BLECentralDisconnectReasonIdle = 7,
  BLECentralDisconnectReasonFailed = 8,
  BLECentralDisconnectReasonBudget = 9,
  BLECentralDisconnectReasonLowBattery = 10,
} BLECentralDisconnectReason;

typedef uint16_t BLECentralCharacteristic;

#define BLE_CENTRAL_CHARACTERISTIC_INVALID ((BLECentralCharacteristic)0)

typedef enum {
  BLECentralPropertyRead = 0x02,
  BLECentralPropertyWriteWithoutResponse = 0x04,
  BLECentralPropertyWrite = 0x08,
  BLECentralPropertyNotify = 0x10,
  BLECentralPropertyIndicate = 0x20,
} BLECentralProperty;

typedef struct {
  BLECentralCharacteristic characteristic;
  uint8_t properties;
} BLECentralDiscovered;

typedef enum {
  BLECentralSubscribeOff = 0,
  BLECentralSubscribeNotify = 1,
  BLECentralSubscribeIndicate = 2,
} BLECentralSubscribeMode;

typedef enum {
  BLECentralChannelClosedLocal = 0,
  BLECentralChannelClosedOpenFailed = 1,
  BLECentralChannelClosedInvalidData = 2,
  BLECentralChannelClosedDisconnected = 3,
  BLECentralChannelClosedTooLong = 4,
  BLECentralChannelClosedSendFailed = 5,
} BLECentralChannelClosedReason;

typedef struct {
  Uuid uuid;
  uint16_t major;
  uint16_t minor;
  bool match_major;
  bool match_minor;
} BLECentralBeaconPattern;

typedef struct {
  BLECentralAddress address;
  int8_t rssi;
  uint16_t major;
  uint16_t minor;
  int8_t measured_power;
} BLECentralBeacon;

typedef void (*BLECentralScanReportHandler)(const BLECentralAdvertisement *advertisement,
                                            void *context);
typedef void (*BLECentralScanDoneHandler)(BLECentralScanDoneReason reason, void *context);
typedef void (*BLECentralConnectedHandler)(const BLECentralConnectionInfo *info, void *context);
typedef void (*BLECentralDisconnectedHandler)(BLECentralDisconnectReason reason, void *context);
typedef void (*BLECentralDiscoverDoneHandler)(BLECentralStatus status,
                                              const BLECentralDiscovered *discovered, size_t count,
                                              void *context);
typedef void (*BLECentralReadDoneHandler)(BLECentralCharacteristic characteristic,
                                          BLECentralStatus status, const uint8_t *data,
                                          size_t length, void *context);
typedef void (*BLECentralOperationDoneHandler)(BLECentralCharacteristic characteristic,
                                               BLECentralStatus status, void *context);
typedef void (*BLECentralValueHandler)(BLECentralCharacteristic characteristic, const uint8_t *data,
                                       size_t length, void *context);
typedef void (*BLECentralChannelOpenedHandler)(void *context);
typedef void (*BLECentralChannelSentHandler)(BLECentralStatus status, void *context);
typedef void (*BLECentralChannelMessageHandler)(const uint8_t *data, size_t length, void *context);
typedef void (*BLECentralChannelClosedHandler)(BLECentralChannelClosedReason reason,
                                               BLECentralStatus status, void *context);
typedef void (*BLECentralEventsLostHandler)(uint32_t count, void *context);
typedef void (*BLECentralBeaconFoundHandler)(const BLECentralBeacon *beacon, void *context);
typedef void (*BLECentralSessionTakenHandler)(void *context);
typedef void (*BLECentralSessionFreeHandler)(void *context);

typedef struct {
  BLECentralScanReportHandler scan_report;
  BLECentralScanDoneHandler scan_done;
  BLECentralConnectedHandler connected;
  BLECentralDisconnectedHandler disconnected;
  BLECentralDiscoverDoneHandler discover_done;
  BLECentralReadDoneHandler read_done;
  BLECentralOperationDoneHandler write_done;
  BLECentralOperationDoneHandler subscribe_done;
  BLECentralValueHandler value;
  BLECentralChannelOpenedHandler channel_opened;
  BLECentralChannelSentHandler channel_sent;
  BLECentralChannelMessageHandler channel_message;
  BLECentralChannelClosedHandler channel_closed;
  BLECentralEventsLostHandler events_lost;
  BLECentralBeaconFoundHandler beacon_found;
  BLECentralSessionTakenHandler session_taken;
  BLECentralSessionFreeHandler session_free;
} BLECentralHandlers;

typedef struct {
  uint32_t scan_ms;
  uint32_t connecting_ms;
  uint32_t connected_ms;
  uint32_t events_lost;
} BLECentralStats;

typedef struct {
  uint32_t scan_ms;
  uint32_t matches;
} BLECentralWatchStats;

typedef struct {
  uint32_t started;
  uint32_t counted_s;
  uint32_t watch_s;
  uint32_t still_s;
  uint32_t watch_scan_s;
  uint32_t watch_scans;
  uint32_t beacons;
  uint32_t motion_samples;
  uint32_t scan_s;
  uint32_t scans;
  uint32_t connecting_s;
  uint32_t attempts;
  uint32_t connected_s;
  uint32_t connections;
  uint32_t fast_s;
  uint32_t low_battery_pauses;
  uint32_t fast_left_s;
  uint32_t app_connection_left_s;
  uint32_t worker_connection_left_s;
  uint32_t background_paused;
  uint32_t watch_receive_ms;
  uint32_t watch_receive_left_ms;
} BLECentralUsage;

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PBL_PLATFORM_FLINT)

BLECentralStatus ble_central_open_with_count(size_t handler_count,
                                             const BLECentralHandlers *handlers, void *context);
void ble_central_close(void);
BLECentralStatus ble_central_scan_start(uint32_t duration_ms);
BLECentralStatus ble_central_scan_stop(void);
BLECentralStatus ble_central_connect(const BLECentralAddress *address, uint32_t timeout_ms);
BLECentralStatus ble_central_disconnect(void);
bool ble_central_get_connection_info(BLECentralConnectionInfo *info);
BLECentralStatus ble_central_gatt_discover(const Uuid *service, const Uuid *characteristics,
                                           size_t count);
BLECentralStatus ble_central_gatt_read(BLECentralCharacteristic characteristic);
BLECentralStatus ble_central_gatt_write(BLECentralCharacteristic characteristic,
                                        const uint8_t *data, size_t length);
BLECentralStatus ble_central_gatt_subscribe(BLECentralCharacteristic characteristic,
                                            BLECentralSubscribeMode mode);
BLECentralStatus ble_central_channel_open(const Uuid *service, const Uuid *to_accessory,
                                          const Uuid *from_accessory);
BLECentralStatus ble_central_channel_open_with_max_length(const Uuid *service,
                                                          const Uuid *to_accessory,
                                                          const Uuid *from_accessory,
                                                          size_t max_length);
BLECentralStatus ble_central_channel_send(const uint8_t *data, size_t length);
BLECentralStatus ble_central_channel_close(void);
BLECentralStatus ble_central_watch_start(const BLECentralBeaconPattern *pattern);
BLECentralStatus ble_central_watch_stop(void);
bool ble_central_get_watch_stats(BLECentralWatchStats *stats);
uint32_t ble_central_get_budget(void);
bool ble_central_get_stats(BLECentralStats *stats);
bool ble_central_get_usage_with_size(BLECentralUsage *usage, size_t size);

#else /* Stock PebbleOS platforms (basalt, chalk, diorite): fallback stubs */

static inline BLECentralStatus ble_central_open_with_count(size_t handler_count,
                                                           const BLECentralHandlers *handlers,
                                                           void *context) {
  (void)handler_count; (void)handlers; (void)context;
  return BLECentralStatusNotSupported;
}
static inline void ble_central_close(void) {}
static inline BLECentralStatus ble_central_scan_start(uint32_t duration_ms) {
  (void)duration_ms;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_scan_stop(void) {
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_connect(const BLECentralAddress *address,
                                                   uint32_t timeout_ms) {
  (void)address; (void)timeout_ms;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_disconnect(void) {
  return BLECentralStatusNotSupported;
}
static inline bool ble_central_get_connection_info(BLECentralConnectionInfo *info) {
  (void)info;
  return false;
}
static inline BLECentralStatus ble_central_gatt_discover(const Uuid *service,
                                                         const Uuid *characteristics,
                                                         size_t count) {
  (void)service; (void)characteristics; (void)count;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_gatt_read(BLECentralCharacteristic characteristic) {
  (void)characteristic;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_gatt_write(BLECentralCharacteristic characteristic,
                                                      const uint8_t *data, size_t length) {
  (void)characteristic; (void)data; (void)length;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_gatt_subscribe(BLECentralCharacteristic characteristic,
                                                          BLECentralSubscribeMode mode) {
  (void)characteristic; (void)mode;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_channel_open(const Uuid *service,
                                                        const Uuid *to_accessory,
                                                        const Uuid *from_accessory) {
  (void)service; (void)to_accessory; (void)from_accessory;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_channel_open_with_max_length(const Uuid *service,
                                                                        const Uuid *to_accessory,
                                                                        const Uuid *from_accessory,
                                                                        size_t max_length) {
  (void)service; (void)to_accessory; (void)from_accessory; (void)max_length;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_channel_send(const uint8_t *data, size_t length) {
  (void)data; (void)length;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_channel_close(void) {
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_watch_start(const BLECentralBeaconPattern *pattern) {
  (void)pattern;
  return BLECentralStatusNotSupported;
}
static inline BLECentralStatus ble_central_watch_stop(void) {
  return BLECentralStatusNotSupported;
}
static inline bool ble_central_get_watch_stats(BLECentralWatchStats *stats) {
  (void)stats;
  return false;
}
static inline uint32_t ble_central_get_budget(void) {
  return 0;
}
static inline bool ble_central_get_stats(BLECentralStats *stats) {
  (void)stats;
  return false;
}
static inline bool ble_central_get_usage_with_size(BLECentralUsage *usage, size_t size) {
  (void)usage; (void)size;
  return false;
}

#endif

#define ble_central_open(...) \
  ble_central_open_with_count(sizeof(BLECentralHandlers) / sizeof(void (*)(void)), __VA_ARGS__)

#define ble_central_get_usage(usage) ble_central_get_usage_with_size(usage, sizeof(*(usage)))
