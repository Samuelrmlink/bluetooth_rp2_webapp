#ifndef C5_HTTP_API_H
#define C5_HTTP_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void http_api_start(void);
/* Queue one {"evt","data"} line. Fast-path short-circuits when no connected
 * client subscribes to the event's topic bit. */
void http_api_emit(const char *topic, const char *json);
/* Mirror a pre-formatted JSON event line to subscribed BLE NUS and Serial RPC
 * clients (filtered by each client's topic mask). */
void http_api_broadcast_raw(const char *line);
/* Queue a pre-formatted JSON event line to one specific BLE-WS connection
 * (used by peer_fwd after per-client csubs filtering). */
void http_api_emit_ble_conn(uint16_t conn, const char *line, size_t len);
void http_api_poll(void);
int http_api_dispatch_line(const char *line, char *out, size_t out_cap);
int http_api_dispatch_serial(int port_id, const char *line, char *out, size_t out_cap);

/* Serial RPC client lifecycle & lock-free topic check (for log_vprintf). */
void http_api_serial_open(int port_id);
void http_api_serial_closed(int port_id);
bool http_api_serial_wants(int port_id, uint16_t topic_bit);

/* Total connected WS + BLE-WS + Serial-RPC clients. */
int http_api_client_count(void);

#endif
