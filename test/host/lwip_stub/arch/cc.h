#ifndef LWIP_TEST_ARCH_CC_H
#define LWIP_TEST_ARCH_CC_H

#include <stdint.h>
#include <stdio.h>

extern void lwip_test_assert_fail(const char *msg);
#define LWIP_PLATFORM_DIAG(x)   do { printf x; } while (0)
#define LWIP_PLATFORM_ASSERT(x) lwip_test_assert_fail(x)
#define LWIP_NO_STDINT_H        0
#define LWIP_NO_INTTYPES_H      0

#endif
