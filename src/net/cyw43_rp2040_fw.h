/* CYW43439 Wi-Fi firmware lives in the shared flash partition, not in either
 * slot image. cyw43_ll.c includes this once. The bytes are the combined blob
 * (wifi, pad to 512, CLM) placed at RP2040_CYW43_OFF by tools/rp2040_pack.py.
 * NVRAM and the Bluetooth firmware stay the SDK's embedded copies. */
#ifndef NET_CYW43_RP2040_FW_H
#define NET_CYW43_RP2040_FW_H

#include <stdint.h>

#include "ota/rp2040_map.h"

#define CYW43_WIFI_FW_LEN (231077)
#define CYW43_CLM_LEN (984)

static const uintptr_t fw_data = RP2040_XIP_BASE + RP2040_CYW43_OFF;

#endif
