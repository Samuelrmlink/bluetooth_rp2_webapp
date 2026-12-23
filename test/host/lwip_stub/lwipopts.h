#ifndef LWIP_TEST_LWIPOPTS_H
#define LWIP_TEST_LWIPOPTS_H

#define NO_SYS               1
#define SYS_LIGHTWEIGHT_PROT 0
#define MEM_LIBC_MALLOC      0
#define MEM_USE_POOLS     0
#define MEM_ALIGNMENT     4
#define MEM_SIZE          20480
#define MEM_STATS         1
#define LWIP_STATS        1
#define MEM_SANITY_CHECK  1
#define LWIP_NETCONN      0
#define LWIP_SOCKET       0

#endif
