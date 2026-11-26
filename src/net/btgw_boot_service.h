/* Force-included into cyw43_ll.c on the RP2040 slot image.
 * The driver calls CYW43_EVENT_POLL_HOOK between firmware blocks. */
#pragma once

void btgw_boot_service(void);

#define CYW43_EVENT_POLL_HOOK btgw_boot_service()
