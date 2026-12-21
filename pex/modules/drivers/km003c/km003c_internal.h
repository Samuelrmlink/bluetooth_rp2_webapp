/* Internal shared definitions for km003c.pex (km003c_app.c, km003c_trigger.c, km003c_dfu.c). */
#ifndef KM003C_INTERNAL_H
#define KM003C_INTERNAL_H

#include "pex.h"
#include "../usb_meter/pex_usb_abi.h"
#include "../usb_meter/meter_abi.h"

#include "km_wire.h"
#include "km_packet.h"
#include "km_crypto.h"
#include "km_auth.h"
#include "km003c_trigger.h"
#include "km003c_dfu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KM_MAX_DEVS           4
#define KM_RX_BUF_CAP         1536u
#define KM_CTRL_TIMEOUT_MS    2000u
#define KM_KEEPALIVE_MS       5000u
#define KM_LIVENESS_MS        9000u
#define KM_STREAM_WD_MS       5000u
#define KM_PRODUCT_WAIT_MS    1500u
#define KM_RECONNECT_RETRY_MS 250u

/* Async USB transfer tag encoding:
 * bits 24..31: tag kind (TAG_KIND_*)
 * bits 16..23: device slot index (0..KM_MAX_DEVS-1)
 * bits  0..15: per-device transfer generation */
enum {
    TAG_KIND_STR      = 1,
    TAG_KIND_OUT      = 2,
    TAG_KIND_IN       = 3,
    TAG_KIND_CDC_CTRL = 4,
    TAG_KIND_CDC_OUT  = 5,
    TAG_KIND_CDC_IN   = 6,
    TAG_KIND_DFU_OUT  = 7,
    TAG_KIND_DFU_IN   = 8,
};

static inline uintptr_t km_make_tag(uint8_t kind, uint8_t slot, uint16_t gen) {
    return ((uintptr_t)kind << 24) | ((uintptr_t)slot << 16) | (uintptr_t)gen;
}

static inline uint8_t km_tag_kind(uintptr_t tag) { return (uint8_t)((tag >> 24) & 0xffu); }
static inline uint8_t km_tag_slot(uintptr_t tag) { return (uint8_t)((tag >> 16) & 0xffu); }
static inline uint16_t km_tag_gen(uintptr_t tag) { return (uint16_t)(tag & 0xffffu); }

/* High-level per-device state */
enum km_dev_state {
    KM_ST_FREE = 0,
    KM_ST_PROBE_STR,  /* waiting for product string to distinguish APP vs BOOT */
    KM_ST_BOOT,       /* bootloader mode (no app handshake sent) */
    KM_ST_HS,         /* running app handshake sequence */
    KM_ST_READY,      /* authenticated, registered with usb_meter.pex */
    KM_ST_COOLDOWN,   /* waiting before retrying handshake */
};

/* Handshake sub-steps (while st == KM_ST_HS) */
enum km_hs_step {
    KM_HS_CONNECT = 0,
    KM_HS_DEVINFO,
    KM_HS_FW,
    KM_HS_CAL,
    KM_HS_HWID,
    KM_HS_AUTH,
    KM_HS_SETTINGS,
    KM_HS_STOP_GRAPH,
    KM_HS_DRAIN,
};

/* Active vendor-bulk async transaction kind */
enum km_txn_kind {
    KM_TXN_NONE = 0,
    KM_TXN_CTRL,      /* 4 B OUT -> optional 64 B IN id-matched <0x40 reply */
    KM_TXN_MEMREAD,   /* 36 B OUT -> confirm IN -> 64 B chunks + ZLP -> decrypt */
    KM_TXN_AUTH,      /* 36 B OUT -> 64 B IN STREAMING_AUTH reply */
    KM_TXN_GETDATA,   /* 4 B OUT -> rx_buf IN id-matched PUTDATA */
    KM_TXN_SETDATA,   /* N B OUT (s_shared_tx) -> short drain */
    KM_TXN_DRAIN,     /* short 20 ms IN reads until timeout/empty */
    KM_TXN_DELAY,     /* non-blocking timer pause before next step */
};

/* Active transaction phase */
enum km_txn_phase {
    KM_PH_IDLE = 0,
    KM_PH_SEND,
    KM_PH_DRAIN_RETRY,
    KM_PH_RECV,
    KM_PH_MEM_DATA,
};

/* Pending command queued from meter_ctrl_fn -> async state machine */
enum km_pending_op {
    KM_OP_NONE = 0,
    KM_OP_START,
    KM_OP_STOP,
    KM_OP_PD_ON,
    KM_OP_PD_OFF,
    KM_OP_REBOOT,
    KM_OP_OFFLINE_LIST,
    KM_OP_OFFLINE_DEL,
    KM_OP_SOFT_RESUME,
    KM_OP_BOOT_RUN_APP,
    KM_OP_BOOT_RESET_DFU,
};

/* Per-device Protocol Trigger state (km003c_trigger.c) */
typedef struct {
    uint8_t  pd_mode;       /* enum km_pdtest_mode */
    uint8_t  qc_proto;      /* enum km_qc_proto */
    uint8_t  qc_active;
    uint8_t  cdc_state;     /* 0=closed, 1=line_coding, 2=ctrl_state, 3=open */
    uint8_t  cdc_busy;
    uint8_t  cdc_rx_pending;
    uint16_t cdc_gen;
    int32_t  qc_target_mv;
    uint64_t cdc_deadline_us;
    uint8_t  cdc_tx[80];
    uint16_t cdc_tx_len;
    uint8_t  cdc_rx[64];
    uint16_t cdc_rx_len;
    char     last_reply[96];
} km_trig_state_t;

/* Per-device recording directory cache (raw preserved for SET_DATA delete rewrite) */
typedef struct {
    uint8_t  raw[KM_DIR_MAX * KM_RECORD_ENTRY];
    uint32_t off[KM_DIR_MAX];
    uint8_t  count;
    uint8_t  valid;
    uint8_t  truncated;
    uint8_t  refreshing;
    uint32_t generation;
    char     err[48];
} km_dir_cache_t;

typedef struct km003c_dev {
    uint8_t  slot;
    uint8_t  st;            /* enum km_dev_state */
    uint8_t  hs_step;       /* enum km_hs_step */
    uint8_t  hs_tries;

    /* USB topology & endpoints */
    uint32_t handle;
    uint16_t vid, pid;
    uint8_t  hub_addr, hub_port;
    uint8_t  num_itf;
    uint8_t  idx_prod;
    uint8_t  vend_itf;
    uint8_t  ep_in;
    uint8_t  ep_out;
    uint8_t  has_cdc;
    uint8_t  cdc_comm_itf;
    uint8_t  cdc_data_itf;
    uint8_t  cdc_ep_in;
    uint8_t  cdc_ep_out;
    uint8_t  cdc_claimed;
    uint8_t  is_boot;

    /* Coordinator registration */
    uint32_t coord_id;
    uint8_t  registered;

    /* Protocol session & streaming state */
    uint8_t  tid;
    uint8_t  rate;          /* enum km_rate */
    uint8_t  streaming;
    uint8_t  want_streaming;
    uint8_t  pd_on;
    uint8_t  want_pd;
    uint8_t  have_hwid;
    uint8_t  fetched_static;
    uint8_t  have_seq;
    uint8_t  have_energy_t;
    uint8_t  open_failures;
    uint8_t  memread_failures;
    uint8_t  silent_restarts;
    int      auth_level;
    int      settings_rate;
    uint16_t last_seq;
    uint32_t sample_seq;
    uint32_t seq_gaps;
    int32_t  last_vbus_uv;
    int32_t  last_ibus_ua;

    uint8_t  hwid[KM_HWID_SIZE];
    char     prod_str[16];
    char     model[24];
    char     fw[24];
    char     hw[16];
    char     serial[32];

    /* Energy & charge accumulators */
    km_energy_accum_t energy_accum;
    km_energy_accum_t charge_accum;
    int64_t           energy_nwh;
    int64_t           charge_nah;
    uint64_t          last_energy_t_us;

    /* Timers & watchdogs */
    uint64_t bound_us;
    uint64_t last_valid_reply_us;
    uint64_t last_keepalive_us;
    uint64_t last_poll_us;
    uint64_t last_adc_rx_us;
    uint64_t stream_start_us;
    uint64_t last_soft_us;
    uint64_t cooldown_until_us;

    /* Async transaction state */
    uint8_t        txn_kind;
    uint8_t        txn_phase;
    uint8_t        txn_tid;
    uint8_t        txn_expect_reply;
    uint8_t        txn_retried_out;
    uint8_t        txn_drain_left;
    uint8_t        txn_mem_honour_enc;
    uint8_t        txn_mem_encrypted;
    uint8_t        txn_mem_retries;
    uint8_t        txn_for_op;
    uint16_t       txn_gen;
    uint16_t       txn_attr;
    uint16_t       txn_tx_len;
    uint32_t       txn_mem_addr;
    uint32_t       txn_mem_size;
    uint64_t       txn_deadline_us;
    km_zlp_state_t txn_zlp;
    uint8_t       *txn_mem_dst;
    size_t         txn_mem_cap;
    const uint8_t *txn_tx_ptr;

    /* Queued high-level command & sub-step */
    uint8_t  op;            /* enum km_pending_op */
    uint8_t  op_step;
    uint8_t  op_arg;
    uint8_t  op_retries;
    uint8_t  op_restart;
    uint8_t  offline_turn;  /* 1 = next READY tick pulls 1 offline window before GET_DATA */
    uint8_t  dir_empty_retried;

    /* Buffers */
    uint8_t  tx_buf[40];
    uint8_t  rx_buf[KM_RX_BUF_CAP];
    uint32_t rx_len;

    /* Per-device directory cache & trigger state */
    km_dir_cache_t  dir;
    km_trig_state_t trig;
} km003c_dev_t;

/* Helpers exposed by km003c_app.c to km003c_trigger.c and km003c_dfu.c */
km003c_dev_t *km003c_dev_at(int idx);
void          km003c_copy_str(char *dst, size_t cap, const char *src);
uint32_t      km003c_rand32(void);
void          km003c_quiesce_for_dfu(km003c_dev_t *d);
void          km003c_set_pd_wanted(km003c_dev_t *d, int on);
void          km003c_notify_state(km003c_dev_t *d);
void          km003c_notify_heartbeat(km003c_dev_t *d);
int           km003c_write_err_json(char *out, size_t cap, const char *msg);

/* Trigger hooks called by km003c_app.c */
void km003c_trigger_reset(km003c_dev_t *d);
int  km003c_trigger_cmd_pdtest(km003c_dev_t *d, const char *params_json, char *out_json, size_t out_cap);
int  km003c_trigger_cmd_qctest(km003c_dev_t *d, const char *params_json, char *out_json, size_t out_cap);
void km003c_trigger_on_usb_event(km003c_dev_t *d, const pex_usb_event_t *ev, const uint8_t *data);
void km003c_trigger_tick(km003c_dev_t *d, uint64_t now_us);

#endif /* KM003C_INTERNAL_H */
