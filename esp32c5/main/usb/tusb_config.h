#ifndef BTGW_ESP_TUSB_CONFIG_H
#define BTGW_ESP_TUSB_CONFIG_H

#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32C5
  #define CFG_TUSB_MCU              OPT_MCU_ESP32C5
#elif CONFIG_IDF_TARGET_ESP32C6
  #define CFG_TUSB_MCU              OPT_MCU_ESP32C6
#else
  #error "esp32c5/main/usb/tusb_config.h: target must be esp32c5 or esp32c6"
#endif

#define CFG_TUSB_OS                 OPT_OS_FREERTOS
#define CFG_TUSB_OS_INC_PATH        freertos/
#define CFG_TUSB_DEBUG              0

#define CFG_TUD_ENABLED             0
#define CFG_TUH_ENABLED             1
#define CFG_TUH_MAX3421             1
#define CFG_TUSB_RHPORT0_MODE       OPT_MODE_HOST

#define CFG_TUH_ENUMERATION_BUFSIZE 512
#define CFG_TUH_HUB                 CONFIG_BTGW_USBH_MAX_HUBS
/* +1 spare slot so over-limit devices can be detected and reported via OVER_LIMIT. */
#define CFG_TUH_DEVICE_MAX          (CONFIG_BTGW_USBH_MAX_DEVICES + 1)
#define CFG_TUH_API_EDPT_XFER       1
#define CFG_TUH_INTERFACE_MAX       8
#define CFG_TUH_ENDPOINT_MAX        8
#define CFG_TUH_TASK_QUEUE_SZ       16
#define CFG_TUH_MAX3421_ENDPOINT_TOTAL (8 + 4 * CONFIG_BTGW_USBH_MAX_DEVICES)

/* All non-hub USB classes are handled by our generic catch-all class driver. */
#define CFG_TUH_HID                 0
#define CFG_TUH_CDC                 0
#define CFG_TUH_MSC                 0
#define CFG_TUH_VENDOR              0
#define CFG_TUH_MIDI                0

#endif
