/*
 * ESP32 bridge for shared src/ headers that include the Pico build's generated
 * autoconf.h. Maps ESP-IDF sdkconfig.h options onto CONFIG_NET_* symbols.
 */
#ifndef BTGW_ESP_GW_COMPAT_AUTOCONF_H
#define BTGW_ESP_GW_COMPAT_AUTOCONF_H

#include "sdkconfig.h"

#ifndef CONFIG_PEX
#define CONFIG_PEX 1
#endif

#ifndef CONFIG_NET_WIREGUARD
#ifdef CONFIG_BTGW_WIREGUARD
#define CONFIG_NET_WIREGUARD 1
#else
#define CONFIG_NET_WIREGUARD 0
#endif
#endif

#ifndef CONFIG_NET_ETH_W5500
#define CONFIG_NET_ETH_W5500 1
#endif

#ifndef CONFIG_NET_GW_LAN
#define CONFIG_NET_GW_LAN 1
#endif

#ifndef CONFIG_OTA_TBYB_REVERT_S
#define CONFIG_OTA_TBYB_REVERT_S 180
#endif

#ifndef CONFIG_PEX_ALLOW_UNSIGNED
#define CONFIG_PEX_ALLOW_UNSIGNED 0
#endif

#endif
