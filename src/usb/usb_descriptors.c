/*
 * USB device descriptors: composite CDC-NCM + CDC-ACM (protocol + optional console).
 *
 * No Raspberry Pi vendor reset interface: this board is flashed over SWD
 * (tools/debug.sh) or OTA, so the interface would only add a descriptor and a
 * dependency on the stdio_usb machinery we otherwise do not want.
 */
#include <stdio.h>
#include "tusb.h"
#include "pico/unique_id.h"
#if CFG_TUD_NCM
#include "net/usb_ncm.h"
#endif

#ifndef USBD_VID
#define USBD_VID 0x2E8A            /* Raspberry Pi */
#endif
#ifndef USBD_PID
#define USBD_PID 0x0009            /* generic Pico SDK device */
#endif

/* Interface indices MUST match the ascending order emitted in desc_config[]. */
enum {
#if CFG_TUD_NCM
    ITF_NUM_NCM,
    ITF_NUM_NCM_DATA,
#endif
#if CFG_TUD_CDC >= 1
    ITF_NUM_CDC,
    ITF_NUM_CDC_DATA,
#endif
#if CFG_TUD_CDC >= 2
    ITF_NUM_CDC_CONSOLE,
    ITF_NUM_CDC_CONSOLE_DATA,
#endif
    ITF_NUM_TOTAL
};

enum {
    STR_LANGID = 0,
    STR_MANUF,
    STR_PRODUCT,
    STR_SERIAL,
#if CFG_TUD_NCM
    STR_NCM,
    STR_MAC,
#endif
#if CFG_TUD_CDC >= 1
    STR_CDC,
#endif
#if CFG_TUD_CDC >= 2
    STR_CDC_CONSOLE,
#endif
};

#define EPNUM_NCM_NOTIF         0x81
#define EPNUM_NCM_OUT           0x02
#define EPNUM_NCM_IN            0x82
#define EPNUM_CDC_NOTIF         0x83
#define EPNUM_CDC_OUT           0x04
#define EPNUM_CDC_IN            0x84
#define EPNUM_CDC_CONSOLE_NOTIF 0x85
#define EPNUM_CDC_CONSOLE_OUT   0x06
#define EPNUM_CDC_CONSOLE_IN    0x86

#if CFG_TUD_NCM
#define NCM_DESC_LEN TUD_CDC_NCM_DESC_LEN
#else
#define NCM_DESC_LEN 0
#endif

#define CDC_DESC_LEN (CFG_TUD_CDC * TUD_CDC_DESC_LEN)
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + NCM_DESC_LEN + CDC_DESC_LEN)

tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USBD_VID,
    .idProduct = USBD_PID,
    /* Bump bcdDevice when CDC-ACM is present so Windows refreshes cached
     * composite device descriptors instead of reusing NCM-only bindings. */
#if CFG_TUD_CDC > 0
    .bcdDevice = 0x0200,
#else
    .bcdDevice = 0x0100,
#endif
    .iManufacturer = STR_MANUF,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1
};

static uint8_t const desc_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 250),
#if CFG_TUD_NCM
    TUD_CDC_NCM_DESCRIPTOR(ITF_NUM_NCM, STR_NCM, STR_MAC, EPNUM_NCM_NOTIF, 64,
                           EPNUM_NCM_OUT, EPNUM_NCM_IN, CFG_TUD_NET_ENDPOINT_SIZE, CFG_TUD_NET_MTU),
#endif
#if CFG_TUD_CDC >= 1
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, STR_CDC, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
#endif
#if CFG_TUD_CDC >= 2
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC_CONSOLE, STR_CDC_CONSOLE, EPNUM_CDC_CONSOLE_NOTIF, 8,
                       EPNUM_CDC_CONSOLE_OUT, EPNUM_CDC_CONSOLE_IN, 64),
#endif
};

uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)&desc_device; }
uint8_t const *tud_descriptor_configuration_cb(uint8_t index) { (void)index; return desc_config; }

static char serial_str[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
#if CFG_TUD_NCM
static char mac_str[13];
extern uint8_t tud_network_mac_address[6];
#endif

static const char *string_desc[] = {
    [STR_MANUF]       = "Raspberry Pi",
    [STR_PRODUCT]     = "Bluetooth RP2 Gateway",
    [STR_SERIAL]      = serial_str,
#if CFG_TUD_NCM
    [STR_NCM]         = "BT Gateway USB Ethernet",
    [STR_MAC]         = mac_str,
#endif
#if CFG_TUD_CDC >= 1
    [STR_CDC]         = "BTGW Protocol",
#endif
#if CFG_TUD_CDC >= 2
    [STR_CDC_CONSOLE] = "BTGW Console",
#endif
};

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t desc[32];
    if (!serial_str[0]) {
        pico_get_unique_board_id_string(serial_str, sizeof(serial_str));
#if CFG_TUD_NCM
        usb_ncm_ensure_mac();
        snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
                 tud_network_mac_address[0], tud_network_mac_address[1], tud_network_mac_address[2],
                 tud_network_mac_address[3], tud_network_mac_address[4], tud_network_mac_address[5]);
#endif
    }
    uint8_t len;
    if (index == 0) {
        desc[1] = 0x0409;
        len = 1;
    } else {
        if (index >= sizeof(string_desc) / sizeof(string_desc[0]) || !string_desc[index]) {
            return NULL;
        }
        const char *s = string_desc[index];
        for (len = 0; len < 31 && s[len]; ++len) {
            desc[1 + len] = s[len];
        }
    }
    desc[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * len + 2));
    return desc;
}
