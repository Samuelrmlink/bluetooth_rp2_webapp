/*
 * JSON string escaping, alone in a file so it can be linked into RP2, ESP32,
 * and host tests without pulling in transports or SDK headers.
 */
#include <stdio.h>

#include "api/json_escape.h"

size_t api_json_escape(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) {
        return 0u;
    }
    if (!src) {
        dst[0] = '\0';
        return 0u;
    }
    size_t n = 0;
    for (; *src && n + 7 < cap; src++) {
        unsigned char ch = (unsigned char)*src;
        switch (ch) {
            case '"':  n += (size_t)snprintf(dst + n, cap - n, "\\\""); break;
            case '\\': n += (size_t)snprintf(dst + n, cap - n, "\\\\"); break;
            case '\n': n += (size_t)snprintf(dst + n, cap - n, "\\n");  break;
            case '\r': n += (size_t)snprintf(dst + n, cap - n, "\\r");  break;
            case '\t': n += (size_t)snprintf(dst + n, cap - n, "\\t");  break;
            default:
                if (ch < 0x20u) {
                    n += (size_t)snprintf(dst + n, cap - n, "\\u%04x", ch);
                } else {
                    dst[n++] = (char)ch;
                }
        }
    }
    if (n < cap) {
        dst[n] = '\0';
    }
    return n;
}
