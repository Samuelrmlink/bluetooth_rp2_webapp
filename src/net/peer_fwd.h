#ifndef BTGW_PEER_FWD_H
#define BTGW_PEER_FWD_H

#include <stdbool.h>
#include "autoconf.h"
#include "api/api.h"

/* One-hop forwarder for a browser websocket on this board. A leading `node`
 * that names another board is stripped and sent on one outgoing websocket
 * to that mDNS name. Replies and events gain `node` on the way back. A
 * frame with no leading node, an empty node, or this board's own hostname
 * is not taken. Returns true when this call owns the text. */
bool peer_fwd_handle(const char *text, void *conn);

/* Callback-based variant for non-HTTP transports (BLE NUS, Serial). Delivers
 * the re-tagged JSON reply via `reply(line, ctx)` instead of http_send_line(). */
#if defined(CONFIG_NET_HTTP_SERVER) && CONFIG_NET_HTTP_SERVER && defined(CONFIG_NET_MDNS) && CONFIG_NET_MDNS
bool peer_fwd_handle_cb(const char *text, api_reply_fn reply, void *ctx);
#else
static inline bool peer_fwd_handle_cb(const char *text, api_reply_fn reply, void *ctx) {
    (void)text;
    (void)reply;
    (void)ctx;
    return false;
}
#endif

/* Abort a dial that is still down after 2500 ms, and reap idle peer sockets. */
void peer_fwd_poll(void);

/* Close all active outgoing peer connections and fail any in-flight waiters. */
void peer_fwd_close_all(void);

/* Drop any per-peer subscription entries belonging to a disconnecting client. */
#if defined(CONFIG_NET_HTTP_SERVER) && CONFIG_NET_HTTP_SERVER
void peer_fwd_client_gone(void *conn, uint32_t epoch);
void peer_fwd_client_gone_cb(api_reply_fn reply, void *ctx);
#else
static inline void peer_fwd_client_gone(void *conn, uint32_t epoch) {
    (void)conn;
    (void)epoch;
}
static inline void peer_fwd_client_gone_cb(api_reply_fn reply, void *ctx) {
    (void)reply;
    (void)ctx;
}
#endif

#endif
