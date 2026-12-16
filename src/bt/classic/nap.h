#ifndef BTGW_CLASSIC_NAP_H
#define BTGW_CLASSIC_NAP_H

#include <stdbool.h>

#include "api/api.h"

struct netif;

/* BNEP. The board can dial a phone NAP, or accept a call from the phone.
 * The netif is "b0". nap_tick flushes cfg/nap.json outside the radio poll. */
void nap_init(void);
void nap_tick(void);
struct netif *nap_uplink_netif(void);

/* Classic BR/EDR discoverable/connectable state (same state as classic.nap
 * "listen", persisted in cfg/nap.json on the next nap_tick). */
bool nap_discoverable_get(void);
void nap_discoverable_set(bool on);

void op_classic_nap(const char *params, api_reply_fn reply, void *ctx, long id);

#endif
