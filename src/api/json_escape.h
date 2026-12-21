#ifndef BTGW_JSON_ESCAPE_H
#define BTGW_JSON_ESCAPE_H

#include <stddef.h>

/* Escape a string into a JSON string body (no surrounding quotes), returning
 * the number of bytes written (excluding the trailing NUL). Handles NULL src
 * and cap == 0 safely; control bytes < 0x20 are RFC 8259 \uXXXX escaped. */
size_t api_json_escape(char *dst, size_t cap, const char *src);

#endif
