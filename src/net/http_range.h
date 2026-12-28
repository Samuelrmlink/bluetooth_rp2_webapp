/* Shared HTTP Range header parser (RFC 9110 §14.1.2) for RP2350 and ESP32.
 *
 * Parses a single byte-range specifier:
 *   - "bytes=<start>-<end>"  (clamped to total_size - 1)
 *   - "bytes=<start>-"       (open-ended to total_size - 1)
 *   - "bytes=-<suffix>"      (last <suffix> bytes, clamped to total_size)
 *
 * Multi-range requests (containing ','), non-"bytes=" units, inverted ranges
 * (end < start), and malformed values return HTTP_RANGE_NONE so callers
 * gracefully fall back to serving 200 OK.
 *
 * Syntactically valid ranges that cannot be satisfied against total_size
 * (e.g. start >= total_size, total_size == 0, or suffix == 0) return
 * HTTP_RANGE_UNSATISFIABLE so callers return 416 Range Not Satisfiable with
 * Content-Range: bytes *\/<total_size>.
 */
#ifndef BTGW_HTTP_RANGE_H
#define BTGW_HTTP_RANGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum {
    HTTP_RANGE_NONE = 0,          /* absent, malformed, or multi-range -> 200 OK */
    HTTP_RANGE_OK = 1,            /* valid satisfiable slice -> 206 Partial Content */
    HTTP_RANGE_UNSATISFIABLE = 2, /* out of bounds / empty file -> 416 Range Not Satisfiable */
} http_range_status_t;

typedef struct {
    uint64_t start; /* inclusive first byte */
    uint64_t end;   /* inclusive last byte */
    uint64_t len;   /* end - start + 1 */
} http_range_t;

static inline bool http_range_parse_u64(const char *s, size_t n, uint64_t *out) {
    if (!s || n == 0) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < '0' || c > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(c - '0');
        if (v > (UINT64_MAX - d) / 10u) {
            return false;
        }
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

static inline http_range_status_t http_range_parse(const char *hdr_val, size_t hdr_len,
                                                   uint64_t total_size, http_range_t *out) {
    if (out) {
        out->start = 0;
        out->end = 0;
        out->len = 0;
    }
    if (!hdr_val || hdr_len == 0) {
        return HTTP_RANGE_NONE;
    }

    /* Trim leading and trailing HTTP OWS (SP / HTAB). */
    while (hdr_len > 0 && (*hdr_val == ' ' || *hdr_val == '\t')) {
        hdr_val++;
        hdr_len--;
    }
    while (hdr_len > 0 && (hdr_val[hdr_len - 1] == ' ' || hdr_val[hdr_len - 1] == '\t')) {
        hdr_len--;
    }

    /* Require case-insensitive "bytes=" prefix. */
    if (hdr_len < 7) {
        return HTTP_RANGE_NONE;
    }
    if (!((hdr_val[0] == 'b' || hdr_val[0] == 'B') &&
          (hdr_val[1] == 'y' || hdr_val[1] == 'Y') &&
          (hdr_val[2] == 't' || hdr_val[2] == 'T') &&
          (hdr_val[3] == 'e' || hdr_val[3] == 'E') &&
          (hdr_val[4] == 's' || hdr_val[4] == 'S') &&
          hdr_val[5] == '=')) {
        return HTTP_RANGE_NONE;
    }

    const char *p = hdr_val + 6;
    size_t n = hdr_len - 6;

    /* Reject multi-range ("bytes=0-1,2-3") gracefully by falling back to 200. */
    if (memchr(p, ',', n) != NULL) {
        return HTTP_RANGE_NONE;
    }

    const char *dash = (const char *)memchr(p, '-', n);
    if (!dash) {
        return HTTP_RANGE_NONE;
    }

    const char *first = p;
    size_t first_len = (size_t)(dash - p);
    const char *last = dash + 1;
    size_t last_len = (size_t)((p + n) - last);

    if (first_len == 0 && last_len == 0) {
        return HTTP_RANGE_NONE;
    }

    uint64_t start = 0;
    uint64_t end = 0;

    if (first_len == 0) {
        /* Suffix byte range: bytes=-<suffix> */
        uint64_t suffix = 0;
        if (!http_range_parse_u64(last, last_len, &suffix)) {
            return HTTP_RANGE_NONE;
        }
        if (suffix == 0 || total_size == 0) {
            return HTTP_RANGE_UNSATISFIABLE;
        }
        start = (suffix >= total_size) ? 0u : (total_size - suffix);
        end = total_size - 1u;
    } else {
        /* Standard byte range: bytes=<start>-[<end>] */
        if (!http_range_parse_u64(first, first_len, &start)) {
            return HTTP_RANGE_NONE;
        }
        if (last_len == 0) {
            /* Open-ended: bytes=<start>- */
            if (total_size == 0 || start >= total_size) {
                return HTTP_RANGE_UNSATISFIABLE;
            }
            end = total_size - 1u;
        } else {
            /* Bounded: bytes=<start>-<end> */
            if (!http_range_parse_u64(last, last_len, &end)) {
                return HTTP_RANGE_NONE;
            }
            if (end < start) {
                return HTTP_RANGE_NONE;
            }
            if (total_size == 0 || start >= total_size) {
                return HTTP_RANGE_UNSATISFIABLE;
            }
            if (end >= total_size) {
                end = total_size - 1u;
            }
        }
    }

    if (out) {
        out->start = start;
        out->end = end;
        out->len = (end - start) + 1u;
    }
    return HTTP_RANGE_OK;
}

static inline http_range_status_t http_range_parse_str(const char *hdr_val,
                                                       uint64_t total_size,
                                                       http_range_t *out) {
    return http_range_parse(hdr_val, hdr_val ? strlen(hdr_val) : 0u, total_size, out);
}

#endif /* BTGW_HTTP_RANGE_H */
