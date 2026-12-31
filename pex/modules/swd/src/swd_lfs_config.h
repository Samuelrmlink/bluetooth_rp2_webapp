/*
 * Freestanding LittleFS utility configuration for PEX SWD modules.
 * Used via -DLFS_CONFIG=swd_lfs_config.h so lfs.c builds cleanly under
 * freestanding clang (-fropi -frwpi) without newlib <string.h>/<inttypes.h>.
 */
#ifndef SWD_LFS_CONFIG_H
#define SWD_LFS_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pex.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PEX_HOST_SIDE
size_t strspn(const char *s, const char *accept);
size_t strcspn(const char *s, const char *reject);
char  *strcpy(char *dst, const char *src);
#endif

#ifndef LFS_TRACE
#define LFS_TRACE(...)
#endif
#ifndef LFS_DEBUG
#define LFS_DEBUG(...)
#endif
#ifndef LFS_WARN
#define LFS_WARN(...)
#endif
#ifndef LFS_ERROR
#define LFS_ERROR(...)
#endif
#ifndef LFS_ASSERT
#define LFS_ASSERT(test)
#endif

static inline uint32_t lfs_max(uint32_t a, uint32_t b) {
    return (a > b) ? a : b;
}

static inline uint32_t lfs_min(uint32_t a, uint32_t b) {
    return (a < b) ? a : b;
}

static inline uint32_t lfs_aligndown(uint32_t a, uint32_t alignment) {
    return a - (a % alignment);
}

static inline uint32_t lfs_alignup(uint32_t a, uint32_t alignment) {
    return lfs_aligndown(a + alignment - 1u, alignment);
}

static inline uint32_t lfs_npw2(uint32_t a) {
#if !defined(LFS_NO_INTRINSICS) && (defined(__GNUC__) || defined(__clang__))
    return (uint32_t)(32 - __builtin_clz(a - 1u));
#else
    uint32_t r = 0;
    uint32_t s;
    a -= 1u;
    s = (a > 0xffffu) << 4; a >>= s; r |= s;
    s = (a > 0xffu  ) << 3; a >>= s; r |= s;
    s = (a > 0xfu   ) << 2; a >>= s; r |= s;
    s = (a > 0x3u   ) << 1; a >>= s; r |= s;
    return (r | (a >> 1)) + 1u;
#endif
}

static inline uint32_t lfs_ctz(uint32_t a) {
#if !defined(LFS_NO_INTRINSICS) && (defined(__GNUC__) || defined(__clang__))
    return (uint32_t)__builtin_ctz(a);
#else
    return lfs_npw2((a & -a) + 1u) - 1u;
#endif
}

static inline uint32_t lfs_popc(uint32_t a) {
#if !defined(LFS_NO_INTRINSICS) && (defined(__GNUC__) || defined(__clang__))
    return (uint32_t)__builtin_popcount(a);
#else
    a = a - ((a >> 1) & 0x55555555u);
    a = (a & 0x33333333u) + ((a >> 2) & 0x33333333u);
    return (((a + (a >> 4)) & 0x0f0f0f0fu) * 0x01010101u) >> 24;
#endif
}

static inline int lfs_scmp(uint32_t a, uint32_t b) {
    return (int)(unsigned)(a - b);
}

static inline uint32_t lfs_fromle32(uint32_t a) {
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    return a;
#else
    return (((uint32_t)((const uint8_t *)&a)[0]) <<  0) |
           (((uint32_t)((const uint8_t *)&a)[1]) <<  8) |
           (((uint32_t)((const uint8_t *)&a)[2]) << 16) |
           (((uint32_t)((const uint8_t *)&a)[3]) << 24);
#endif
}

static inline uint32_t lfs_tole32(uint32_t a) {
    return lfs_fromle32(a);
}

static inline uint32_t lfs_frombe32(uint32_t a) {
#if !defined(LFS_NO_INTRINSICS) && (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    return __builtin_bswap32(a);
#else
    return (((uint32_t)((const uint8_t *)&a)[0]) << 24) |
           (((uint32_t)((const uint8_t *)&a)[1]) << 16) |
           (((uint32_t)((const uint8_t *)&a)[2]) <<  8) |
           (((uint32_t)((const uint8_t *)&a)[3]) <<  0);
#endif
}

static inline uint32_t lfs_tobe32(uint32_t a) {
    return lfs_frombe32(a);
}

uint32_t lfs_crc(uint32_t crc, const void *buffer, size_t size);

static inline void *lfs_malloc(size_t size) {
    (void)size;
    return NULL;
}

static inline void lfs_free(void *p) {
    (void)p;
}

#ifdef __cplusplus
}
#endif

#endif
