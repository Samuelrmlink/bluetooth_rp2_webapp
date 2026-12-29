#ifndef BTGW_HTTP_H
#define BTGW_HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "autoconf.h"
#include "api/pipe_sub.h"

#if CONFIG_NET_HTTP_SERVER

void http_server_start(void);

/* Send one text frame to a single WebSocket client. ctx is the opaque
 * per-connection token the API dispatcher was handed -- a conns[] slot, never a
 * raw tcp_pcb*, so it stays safely checkable even if that connection has since
 * closed and the slot was reused. */
void http_send_line(void *ctx, const char *line);

/* Fan-out to every connected WebSocket client whose pipe_sub allows the event. */
void http_broadcast_line_masked(uint16_t topic_bit, const char *line);
int http_broadcast_line_masked_drops(uint16_t topic_bit, const char *line);
int http_broadcast_core_drops(uint16_t core_bit, pipe_rate_t rate, uint32_t now_ms, const char *line);
int http_broadcast_pex_drops(int mod_slot, int ev_id, pipe_rate_t rate, uint32_t now_ms, const char *line);
bool http_any_wants_pex(int mod_slot, int ev_id);
void http_rebind_all_subs(void);

/* Originating-pipe identity & targeted Class 2 delivery. */
pipe_ref_t http_conn_pipe_ref(void *ctx);
bool http_send_to_pipe(pipe_ref_t ref, const char *line);
pipe_sub_t *http_conn_pipe_sub(void *ctx);

/* Fan-out to connected WebSocket clients selected by a per-client filter callback. */
typedef bool (*http_ws_filter_fn)(void *conn, uint32_t epoch, uint16_t conn_sub_mask, void *user);
void http_broadcast_filtered(const char *line, http_ws_filter_fn filter, void *user);

/* Bitwise OR of sub_mask across all currently connected WebSocket clients. */
uint16_t http_any_sub_mask(void);

/* Get/set the topic subscription mask for an HTTP WebSocket client ctx.
 * Returns false if ctx is not an active HTTP WebSocket connection. */
bool http_conn_get_sub_mask(void *ctx, uint16_t *out);
bool http_conn_set_sub_mask(void *ctx, uint16_t mask);

/* Call once after a batch of send/broadcast calls. The per-line tcp_output()
 * was deliberately removed so lines coalesce into MSS-sized segments; without
 * this they would sit in the send buffer until something else flushed them. */
void http_flush_ws(void);
/* Moves /api/sd transfers along (main loop; a no-op without CONFIG_SD). */
void http_sd_pump(void);
/* Writes the JSON reply for a batch delete the same turn the last path goes. */
void http_jobs_pump(void);

/* Frames this client lost to a full send buffer. Surfaced rather than silently
 * dropped, because a stalled link otherwise looks like missing data. */
uint32_t http_conn_dropped(void *ctx);

/* True when one bulk frame of `frame_len` bytes may be written to this
 * websocket without eating the reserve telemetry needs. Arms the one-bulk
 * per turn flag. A null ctx, or a ctx that is not a live websocket (POST
 * /api/op), is allowed: that path is not the streaming link. */
bool http_ws_bulk_ok(void *ctx, uint16_t frame_len);

int http_client_count(void);

/* epoch is 0 when ctx is not a connection slot. live is true only while that
 * same websocket is still the one peer_fwd stored. */
uint32_t http_conn_epoch(void *ctx);
bool http_conn_live(void *ctx, uint32_t epoch);

/* The peer proxy finished with a connection it had taken over. Drops the
 * HTTP slot. The caller closes the pcb. */
struct tcp_pcb;
void http_conn_release(struct tcp_pcb *pcb);

#else

static inline void http_server_start(void) {}
static inline void http_send_line(void *ctx, const char *line) {
    (void)ctx;
    (void)line;
}
static inline void http_broadcast_line_masked(uint16_t topic_bit, const char *line) {
    (void)topic_bit;
    (void)line;
}
static inline int http_broadcast_line_masked_drops(uint16_t topic_bit, const char *line) {
    (void)topic_bit;
    (void)line;
    return 0;
}
static inline int http_broadcast_core_drops(uint16_t core_bit, pipe_rate_t rate, uint32_t now_ms, const char *line) {
    (void)core_bit; (void)rate; (void)now_ms; (void)line;
    return 0;
}
static inline int http_broadcast_pex_drops(int mod_slot, int ev_id, pipe_rate_t rate, uint32_t now_ms, const char *line) {
    (void)mod_slot; (void)ev_id; (void)rate; (void)now_ms; (void)line;
    return 0;
}
static inline bool http_any_wants_pex(int mod_slot, int ev_id) {
    (void)mod_slot; (void)ev_id;
    return false;
}
static inline void http_rebind_all_subs(void) {}
static inline pipe_ref_t http_conn_pipe_ref(void *ctx) {
    (void)ctx;
    pipe_ref_t r = {0, 0, 0, 0};
    return r;
}
static inline bool http_send_to_pipe(pipe_ref_t ref, const char *line) {
    (void)ref; (void)line;
    return false;
}
static inline pipe_sub_t *http_conn_pipe_sub(void *ctx) {
    (void)ctx;
    return NULL;
}
typedef bool (*http_ws_filter_fn)(void *conn, uint32_t epoch, uint16_t conn_sub_mask, void *user);
static inline void http_broadcast_filtered(const char *line, http_ws_filter_fn filter, void *user) {
    (void)line;
    (void)filter;
    (void)user;
}
static inline uint16_t http_any_sub_mask(void) { return 0; }
static inline bool http_conn_get_sub_mask(void *ctx, uint16_t *out) {
    (void)ctx;
    (void)out;
    return false;
}
static inline bool http_conn_set_sub_mask(void *ctx, uint16_t mask) {
    (void)ctx;
    (void)mask;
    return false;
}
static inline void http_flush_ws(void) {}
static inline void http_sd_pump(void) {}
static inline void http_jobs_pump(void) {}
static inline uint32_t http_conn_dropped(void *ctx) {
    (void)ctx;
    return 0;
}
static inline bool http_ws_bulk_ok(void *ctx, uint16_t frame_len) {
    (void)ctx;
    (void)frame_len;
    return true;
}
static inline int http_client_count(void) { return 0; }
static inline uint32_t http_conn_epoch(void *ctx) {
    (void)ctx;
    return 0;
}
static inline bool http_conn_live(void *ctx, uint32_t epoch) {
    (void)ctx;
    (void)epoch;
    return false;
}

#endif

#endif
