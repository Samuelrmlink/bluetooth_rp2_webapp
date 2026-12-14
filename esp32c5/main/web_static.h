#ifndef BTGW_WEB_STATIC_H
#define BTGW_WEB_STATIC_H
/* Gzipped web assets from LittleFS (the RP2350's rules). Chip-neutral. */
#include <stdbool.h>
#include <stdlib.h>

#include "esp_http_server.h"

/* GET handler body. no_assets answers the root when the board has no
 * index.html(.gz). */
esp_err_t web_static_get(httpd_req_t *req, esp_err_t (*no_assets)(httpd_req_t *));
/* index.html or index.html.gz at the LittleFS root. */
bool web_static_has_index(void);

#endif
