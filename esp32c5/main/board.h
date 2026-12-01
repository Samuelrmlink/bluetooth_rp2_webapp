#ifndef BTGW_BOARD_H
#define BTGW_BOARD_H
/*
 * The chip this image is built for. One ESP-IDF project builds both the
 * ESP32-C5 and the ESP32-C6. idf.py set-target (or -DIDF_TARGET) picks one.
 * BTGW_BOARD is sys.info.board and the mDNS board= TXT. BTGW_HOST_PREFIX
 * starts the mDNS host name. BTGW_PEX_ARCH is the PEX target short name,
 * the middle of pex/<name>.<arch>.pex.
 */
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32C6
#define BTGW_BOARD        "esp32c6"
#define BTGW_HOST_PREFIX  "ESP32C6"
#define BTGW_PEX_ARCH     "c6"
#elif CONFIG_IDF_TARGET_ESP32C5
#define BTGW_BOARD        "esp32c5"
#define BTGW_HOST_PREFIX  "ESP32C5"
#define BTGW_PEX_ARCH     "c5"
#else
#error "btgw ESP-IDF image: target must be esp32c5 or esp32c6"
#endif

#define BTGW_FIRMWARE     "btgw-" BTGW_BOARD

#endif
