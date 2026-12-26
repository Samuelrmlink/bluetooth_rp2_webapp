#ifndef C5_PEER_HTTP_PROXY_H
#define C5_PEER_HTTP_PROXY_H

#include "esp_err.h"
#include "esp_http_server.h"

/* HTTP reverse proxy handler for /api/peer/<name>/<rest>.
 * Resolves <name> via the mDNS peer table and forwards GET/POST/PUT/DELETE
 * requests to that peer's HTTP server, streaming headers and body back. */
esp_err_t peer_http_proxy_handler(httpd_req_t *req);

#endif
