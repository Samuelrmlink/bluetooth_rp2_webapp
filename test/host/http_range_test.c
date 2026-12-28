/* Host unit test for src/net/http_range.h (shared HTTP Range parser). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "net/http_range.h"

static int checks, failed;
#define CHECK(c, msg) do {                                                \
    checks++;                                                             \
    if (!(c)) {                                                           \
        failed++;                                                         \
        printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg);               \
    }                                                                     \
} while (0)

static void expect_ok(const char *hdr, uint64_t total,
                      uint64_t want_start, uint64_t want_end, uint64_t want_len,
                      const char *label) {
    http_range_t r;
    http_range_status_t st = http_range_parse_str(hdr, total, &r);
    CHECK(st == HTTP_RANGE_OK, label);
    CHECK(r.start == want_start, label);
    CHECK(r.end == want_end, label);
    CHECK(r.len == want_len, label);
}

static void expect_status(const char *hdr, uint64_t total,
                          http_range_status_t want, const char *label) {
    http_range_t r = { 99, 99, 99 };
    http_range_status_t st = http_range_parse_str(hdr, total, &r);
    CHECK(st == want, label);
    CHECK(r.start == 0 && r.end == 0 && r.len == 0, label);
}

int main(void) {
    /* Absent / empty */
    expect_status(NULL, 1024, HTTP_RANGE_NONE, "null header");
    expect_status("", 1024, HTTP_RANGE_NONE, "empty header");
    expect_status("   ", 1024, HTTP_RANGE_NONE, "whitespace header");

    /* Valid bounded ranges */
    expect_ok("bytes=0-16383", 100000, 0, 16383, 16384, "first 16 KiB slice");
    expect_ok("bytes=16384-32767", 100000, 16384, 32767, 16384, "second 16 KiB slice");
    expect_ok("bytes=0-0", 1, 0, 0, 1, "single byte 0-0 on 1-byte file");
    expect_ok("bytes=0-0", 1000, 0, 0, 1, "single byte 0-0 on 1000-byte file");
    expect_ok("bytes=999-999", 1000, 999, 999, 1, "last byte total-1");
    expect_ok("bytes=0-999", 1000, 0, 999, 1000, "exact full file range");

    /* Open-ended ranges */
    expect_ok("bytes=0-", 1000, 0, 999, 1000, "open-ended from 0");
    expect_ok("bytes=500-", 1000, 500, 999, 500, "open-ended mid-file");
    expect_ok("bytes=999-", 1000, 999, 999, 1, "open-ended at last byte");

    /* Clamping past EOF */
    expect_ok("bytes=0-999999", 1000, 0, 999, 1000, "clamp end past EOF from 0");
    expect_ok("bytes=900-16383", 1000, 900, 999, 100, "clamp tail slice past EOF");
    expect_ok("bytes=999-1000", 1000, 999, 999, 1, "clamp single last byte");

    /* Suffix ranges */
    expect_ok("bytes=-100", 1000, 900, 999, 100, "suffix 100 bytes");
    expect_ok("bytes=-1", 1000, 999, 999, 1, "suffix 1 byte");
    expect_ok("bytes=-5000", 1000, 0, 999, 1000, "suffix larger than file clamps to 0");
    expect_status("bytes=-0", 1000, HTTP_RANGE_UNSATISFIABLE, "suffix 0 is 416");
    expect_status("bytes=-10", 0, HTTP_RANGE_UNSATISFIABLE, "suffix on empty file is 416");

    /* Case-insensitive unit & OWS trimming */
    expect_ok("BYTES=0-9", 100, 0, 9, 10, "uppercase BYTES=");
    expect_ok("  Bytes=10-19 \t", 100, 10, 19, 10, "trimmed mixed-case Bytes=");

    /* Empty file & unsatisfiable (416) */
    expect_status("bytes=0-0", 0, HTTP_RANGE_UNSATISFIABLE, "empty file 0-0 -> 416");
    expect_status("bytes=0-", 0, HTTP_RANGE_UNSATISFIABLE, "empty file 0- -> 416");
    expect_status("bytes=0-100", 0, HTTP_RANGE_UNSATISFIABLE, "empty file 0-100 -> 416");
    expect_status("bytes=1000-1000", 1000, HTTP_RANGE_UNSATISFIABLE, "start == total -> 416");
    expect_status("bytes=1000-", 1000, HTTP_RANGE_UNSATISFIABLE, "open-ended start == total -> 416");
    expect_status("bytes=5000-6000", 1000, HTTP_RANGE_UNSATISFIABLE, "start > total -> 416");

    /* Malformed and multi-range -> graceful fallback to 200 (HTTP_RANGE_NONE) */
    expect_status("bytes=0-1,2-3", 1000, HTTP_RANGE_NONE, "multi-range falls back to 200");
    expect_status("bytes=0-10, 20-30", 1000, HTTP_RANGE_NONE, "multi-range with space falls back to 200");
    expect_status("bytes=100-50", 1000, HTTP_RANGE_NONE, "inverted end < start falls back to 200");
    expect_status("items=0-10", 1000, HTTP_RANGE_NONE, "wrong unit falls back to 200");
    expect_status("byte=0-10", 1000, HTTP_RANGE_NONE, "singular byte= falls back to 200");
    expect_status("bytes=", 1000, HTTP_RANGE_NONE, "empty spec falls back to 200");
    expect_status("bytes=-", 1000, HTTP_RANGE_NONE, "bare dash falls back to 200");
    expect_status("bytes=100", 1000, HTTP_RANGE_NONE, "missing dash falls back to 200");
    expect_status("bytes=abc-def", 1000, HTTP_RANGE_NONE, "non-digit falls back to 200");
    expect_status("bytes=0-10x", 1000, HTTP_RANGE_NONE, "trailing junk falls back to 200");
    expect_status("bytes=+0-10", 1000, HTTP_RANGE_NONE, "leading plus falls back to 200");
    expect_status("bytes=-10-20", 1000, HTTP_RANGE_NONE, "negative start falls back to 200");
    expect_status("bytes=10--20", 1000, HTTP_RANGE_NONE, "double dash falls back to 200");
    expect_status("bytes=99999999999999999999999-", 1000, HTTP_RANGE_NONE, "start u64 overflow");
    expect_status("bytes=0-99999999999999999999999", 1000, HTTP_RANGE_NONE, "end u64 overflow");

    /* Large 64-bit offsets (> 4 GiB, exFAT SD card logs) */
    uint64_t ten_gb = 10000000000ULL;
    expect_ok("bytes=5000000000-5000032767", ten_gb,
              5000000000ULL, 5000032767ULL, 32768ULL, "64-bit bounded slice > 4 GiB");
    expect_ok("bytes=9999999990-", ten_gb,
              9999999990ULL, 9999999999ULL, 10ULL, "64-bit open-ended tail > 4 GiB");
    expect_ok("bytes=9999999990-10000010000", ten_gb,
              9999999990ULL, 9999999999ULL, 10ULL, "64-bit clamped tail > 4 GiB");
    expect_status("bytes=10000000000-10000000010", ten_gb,
                  HTTP_RANGE_UNSATISFIABLE, "64-bit start == total -> 416");

    /* Non-NUL-terminated header slice (exact hdr_len honored) */
    {
        const char raw[] = "bytes=10-29,garbage-after-len";
        http_range_t r;
        http_range_status_t st = http_range_parse(raw, 11, 100, &r);
        CHECK(st == HTTP_RANGE_OK && r.start == 10 && r.end == 29 && r.len == 20,
              "non-NUL-terminated slice stops at hdr_len");
    }

    /* NULL out pointer does not crash */
    CHECK(http_range_parse_str("bytes=0-9", 100, NULL) == HTTP_RANGE_OK, "NULL out pointer");

    printf("http_range_test: %d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
