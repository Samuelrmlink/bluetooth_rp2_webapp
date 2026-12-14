#ifndef MCUMGR_SMP_CBOR_H
#define MCUMGR_SMP_CBOR_H

#include <stddef.h>
#include <stdint.h>

/* SMP v1/v2 8-byte big-endian header */
#define SMP_OP_READ          0u
#define SMP_OP_READ_RSP      1u
#define SMP_OP_WRITE         2u
#define SMP_OP_WRITE_RSP     3u

#define SMP_GRP_OS           0u
#define SMP_GRP_IMG          1u

#define SMP_OS_ECHO          0u
#define SMP_OS_RESET         5u
#define SMP_OS_PARAMS        6u

#define SMP_IMG_STATE        0u
#define SMP_IMG_UPLOAD       1u

#define SMP_HDR_LEN          8u

typedef struct {
    uint8_t  op;
    uint8_t  flags;
    uint16_t len;
    uint16_t group;
    uint8_t  seq;
    uint8_t  id;
} smp_hdr_t;

void smp_hdr_encode(uint8_t out[SMP_HDR_LEN], const smp_hdr_t *h);
int  smp_hdr_decode(const uint8_t *in, size_t n, smp_hdr_t *h);

/* Minimal definite-length CBOR writer */
typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    int      err;
} smp_cw_t;

void smp_cw_init(smp_cw_t *w, uint8_t *buf, size_t cap);
void smp_cw_map(smp_cw_t *w, uint32_t pairs);
void smp_cw_uint(smp_cw_t *w, uint64_t v);
void smp_cw_bool(smp_cw_t *w, int b);
void smp_cw_tstr(smp_cw_t *w, const char *s);
void smp_cw_bstr(smp_cw_t *w, const uint8_t *p, size_t n);

/* Parsed MCUmgr response summary */
#define SMP_MAX_SLOTS 4

typedef struct {
    uint32_t image;
    uint32_t slot;
    char     version[32];
    uint8_t  hash[32];
    uint8_t  has_hash;
    uint8_t  bootable;
    uint8_t  pending;
    uint8_t  confirmed;
    uint8_t  active;
    uint8_t  permanent;
} smp_slot_t;

typedef struct {
    int        has_rc;
    int32_t    rc;
    int        has_err;
    uint32_t   err_group;
    int32_t    err_rc;
    int        has_off;
    uint32_t   off;
    int        has_params;
    uint32_t   buf_size;
    uint32_t   buf_count;
    int        has_echo;
    char       echo[96];
    int        n_slots;
    smp_slot_t slots[SMP_MAX_SLOTS];
} smp_rsp_t;

/* Parse CBOR map payload of an SMP response. Returns 0 on success, <0 on format error. */
int smp_cbor_parse_rsp(const uint8_t *data, size_t len, smp_rsp_t *out);

#endif
