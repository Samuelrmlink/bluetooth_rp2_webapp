#ifndef C5_PEER_FWD_H
#define C5_PEER_FWD_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_http_server.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef void (*peer_fwd_on_reply)(const char *json, void *user);

/* Client transport kinds for per-client upstream sys.sub aggregation. */
enum {
    PEER_CLI_WS     = 1, /* cli_id = httpd sockfd */
    PEER_CLI_BLE    = 2, /* cli_id = NimBLE conn_handle */
    PEER_CLI_SERIAL = 3, /* cli_id = 0 (USB) or 1 (UART) */
};

/* Browser text whose first key is "node" is forwarded one hop. Empty node,
 * no node, or this board's own hostname returns false so the caller runs
 * the frame locally. True means the frame was forwarded or answered. */
bool peer_fwd_handle(const char *text, int browser_fd);

/* Same one-hop forwarding for non-HTTP transports (BLE NUS, Serial RPC).
 * Re-tagged replies ({"node":"<peer>","id":...,...}) and errors are
 * delivered via fn(json, user). */
bool peer_fwd_handle_cb(const char *text, peer_fwd_on_reply fn, void *user);

/* One-hop forwarding with explicit client identity for per-client sys.sub
 * aggregation and event filtering. */
bool peer_fwd_handle_client(const char *text, uint8_t cli_type, int32_t cli_id,
                            peer_fwd_on_reply fn, void *user);

/* Notify peer_fwd that a client disconnected so its csubs are cleared and
 * upstream want_mask is updated. */
void peer_fwd_client_closed(uint8_t cli_type, int32_t cli_id);

/* Register poll_task handle so on_recv() wakes it immediately via xTaskNotifyGive(). */
void peer_fwd_set_poll_task(TaskHandle_t task);

/* 2.5 s dial abort, 10 s call timeout, 60 s idle close, and upstream sub sync. */
void peer_fwd_poll(void);

/* Close all active outgoing peer connections and fail any in-flight waiters. */
void peer_fwd_close_all(void);

void peer_fwd_bind(httpd_handle_t server);

/* One local op to a named peer on the same socket and id map. The bytes on
 * the wire have no node. If this returns true, fn is called exactly once,
 * on the httpd task, with the reply JSON (also with no node). The pointer
 * is only valid for that call. On false, fn is not called and *why is a
 * short literal when why is non-NULL. Do not call this from the lwIP tcpip
 * thread. */
bool peer_fwd_call(const char *name, const char *local_json,
                   peer_fwd_on_reply fn, void *user, const char **why);

#endif
