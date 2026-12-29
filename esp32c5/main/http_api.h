#ifndef C5_HTTP_API_H
#define C5_HTTP_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "api/pipe_sub.h"

void http_api_start(void);
/* Queue one core domain {"evt","data"} line (Class 3, default PIPE_RATE_MED). */
void http_api_emit(const char *topic, const char *json);
/* Queue one core domain {"evt","data"} line with explicit domain bit and rate class. */
void http_api_emit_bit(uint16_t core_bit, pipe_rate_t rate, const char *topic, const char *json);
/* Queue one PEX module {"evt","data"} line (Class 3, filtered by catalog slot + ev_id). */
void http_api_emit_pex(int slot, int ev_id, pipe_rate_t rate, const char *topic, const char *json);
/* Queue one Class 2 originating-pipe async reply (optionally tagging "rid").
 * Returns true if delivered/queued, false if target pipe is gone or stale epoch. */
bool http_api_emit_to(pipe_ref_t dst, long rid, const char *topic, const char *json);
/* Current RPC caller pipe and request id (valid during RPC dispatch). */
pipe_ref_t http_api_current_pipe(void);
long http_api_current_rpc_id(void);
/* Side-effect-free producer short-circuit check for PEX modules. */
bool http_api_any_wants_pex(int slot, int ev_id);
/* Rebind all live pipe subscriptions after PEX catalog load/unload. */
void http_api_rebind_all_subs(void);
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
