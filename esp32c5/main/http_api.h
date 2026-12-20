#ifndef C5_HTTP_API_H
#define C5_HTTP_API_H

#include <stddef.h>

void http_api_start(void);
/* Queue one {"evt","data"} line. http_api_poll drains it and, once a second,
 * queues tel.sample (heap and uptime). File chunks wait while the queue
 * is not empty. */
void http_api_emit(const char *topic, const char *json);
/* Mirror a pre-formatted JSON event line (e.g. from peer_fwd) to Serial RPC
 * and subscribed BLE NUS clients. */
void http_api_broadcast_raw(const char *line);
void http_api_poll(void);
int http_api_dispatch_line(const char *line, char *out, size_t out_cap);

#endif
