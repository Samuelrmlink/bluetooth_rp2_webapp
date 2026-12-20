/* KM003C Protocol Trigger (PDTEST / QCTEST) parser and async driver API.
 *
 * Matches km003c_rp2_webapp/src/proto/proto.c:650-732:
 *   PDTEST: MODE IDLE|SNIFFER|MONITOR|EMARKER | QUERY | CTRL <hex> | DATA <hex>
 *   QCTEST: SELECT QC2|QC3|FCP|AFC|SCP | POLLSEL | TRIGGER | POLL | VOLT <v> | AUTO | EXIT
 */
#ifndef KM003C_TRIGGER_H
#define KM003C_TRIGGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum km_pdtest_op {
    KM_PDTEST_MODE  = 0,
    KM_PDTEST_QUERY = 1,
    KM_PDTEST_CTRL  = 2,
    KM_PDTEST_DATA  = 3,
};

enum km_pdtest_mode {
    KM_PDMODE_IDLE    = 0,
    KM_PDMODE_SNIFFER = 1,
    KM_PDMODE_MONITOR = 2,
    KM_PDMODE_EMARKER = 3,
};

enum km_qctest_op {
    KM_QCTEST_SELECT  = 0,
    KM_QCTEST_POLLSEL = 1,
    KM_QCTEST_TRIGGER = 2,
    KM_QCTEST_POLL    = 3,
    KM_QCTEST_VOLT    = 4,
    KM_QCTEST_AUTO    = 5,
    KM_QCTEST_EXIT    = 6,
};

enum km_qc_proto {
    KM_QC_NONE = 0,
    KM_QC_QC2  = 1,
    KM_QC_QC3  = 2,
    KM_QC_FCP  = 3,
    KM_QC_AFC  = 4,
    KM_QC_SCP  = 5,
};

#define KM_TRIG_HEX_MAX 64u

typedef struct {
    uint8_t op;                    /* enum km_pdtest_op */
    uint8_t mode;                  /* enum km_pdtest_mode (for KM_PDTEST_MODE) */
    uint8_t data_len;              /* 1..64 (for CTRL / DATA) */
    uint8_t data[KM_TRIG_HEX_MAX]; /* decoded raw bytes */
} km_pdtest_req_t;

typedef struct {
    uint8_t op;    /* enum km_qctest_op */
    uint8_t proto; /* enum km_qc_proto (for KM_QCTEST_SELECT) */
    int32_t value; /* voltage / step (for KM_QCTEST_VOLT) */
} km_qctest_req_t;

/* Pure C parsers (host-testable, no PEX runtime dependency).
 * Accept either ASCII form ("MODE SNIFFER", "CTRL 4100", "SELECT QC2", "VOLT 9000")
 * or JSON form ({"op":"MODE","mode":"SNIFFER"}, {"cmd":"SELECT QC2"}, ...).
 * Returns 0 on success, -1 on invalid syntax/arguments. */
int km_trigger_parse_pdtest(const char *input, km_pdtest_req_t *out);
int km_trigger_parse_qctest(const char *input, km_qctest_req_t *out);

const char *km_pdmode_name(uint8_t mode);
const char *km_qcproto_name(uint8_t proto);

/* Formats the CDC-ACM command bytes for a parsed PDTEST or QCTEST request.
 * Returns byte length (>0) or 0 on error. */
size_t km_trigger_format_pd_cmd(const km_pdtest_req_t *req, uint8_t *out, size_t cap);
size_t km_trigger_format_qc_cmd(const km_qctest_req_t *req, uint8_t *out, size_t cap);

#endif /* KM003C_TRIGGER_H */
