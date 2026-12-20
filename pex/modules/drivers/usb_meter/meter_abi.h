#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Common binary ABI between individual USB meter driver PEX modules
 * (km003c.pex, km001.pex, future fnirsi.pex, ...) and the shared
 * logging / telemetry / UI coordinator module (usb_meter.pex).
 *
 * Drivers locate the coordinator at runtime via:
 *   pex_mod_t *coord = pex_find("usb_meter");
 *   void *fn = pex_sym(coord, "meter_coord_api");
 * and call its exported C vtable via pex_call() with zero JSON overhead
 * at up to 1000 SPS.
 */

#define METER_ABI_VERSION      1u
#define METER_MAX_CHANNELS     8u
#define METER_MAX_RATES        8u
#ifdef PEX_HOST_SIDE
#define METER_MAX_DEVICES      8u
#else
#define METER_MAX_DEVICES      4u
#endif

/* Axis / visual grouping hints for the shared adaptive Graph UI */
enum {
    METER_AXIS_VOLT   = 0, /* VBUS, D+, D-, CC1, CC2 (V) */
    METER_AXIS_CURR   = 1, /* IBUS (A) */
    METER_AXIS_POWER  = 2, /* P (W) */
    METER_AXIS_TEMP   = 3, /* Temperature (C) */
    METER_AXIS_OTHER  = 4,
};

/* Capability flags advertised by each meter driver */
enum {
    METER_CAP_PD       = 1u << 0, /* USB-PD packet sniffer */
    METER_CAP_CC       = 1u << 1, /* CC1/CC2 voltage channels */
    METER_CAP_DPDM     = 1u << 2, /* D+/D- voltage channels */
    METER_CAP_TEMP     = 1u << 3, /* Temperature channel */
    METER_CAP_OFFLINE  = 1u << 4, /* On-meter flash recordings */
    METER_CAP_OFFDEL   = 1u << 5, /* Can delete on-meter recordings */
    METER_CAP_RECORD   = 1u << 6, /* On-meter recorder start/stop (KM001) */
    METER_CAP_RECCFG   = 1u << 7, /* On-meter recorder config */
    METER_CAP_SPEED    = 1u << 8, /* On-meter internal sample speed */
    METER_CAP_COUNTERS = 1u << 9, /* On-meter 5-channel energy counters */
    METER_CAP_REGS     = 1u << 10,/* FUSB302B PHY register dump */
    METER_CAP_PDTEST   = 1u << 11,/* USB-PD trigger / monitor / e-marker */
    METER_CAP_QCTEST   = 1u << 12,/* QC2/QC3/FCP/AFC/SCP fast-charge trigger */
    METER_CAP_DFU      = 1u << 13,/* Firmware DFU flasher (.mencrypt / boot) */
    METER_CAP_REBOOT   = 1u << 14,/* Software reboot / USB reset command */
};

typedef struct {
    char     id[12];       /* e.g. "vbus", "ibus", "dp", "dm", "cc1", "cc2", "temp" */
    char     label[16];    /* e.g. "VBUS", "Current", "D+", "CC1", "Temp" */
    char     unit[6];      /* e.g. "V", "A", "W", "C" */
    uint8_t  axis;         /* METER_AXIS_* */
    uint8_t  decimals;     /* display decimals (2..4) */
    int32_t  scale_num;    /* physical value = raw_i32 * scale_num / scale_den */
    int32_t  scale_den;    /* e.g. 1 / 1000000 for uV->V or uA->A, 1 / 1000 for mV->V */
    uint32_t color_rgb;    /* suggested hex color, e.g. 0xF59E0B */
    uint8_t  default_on;   /* 1 = enabled by default in shared graph */
    uint8_t  _pad[3];
} meter_channel_t;

typedef struct {
    uint32_t usb_handle;              /* Group 20 dev_handle */
    uint16_t vid, pid;
    uint8_t  hub_addr, hub_port;
    uint8_t  is_bootloader;           /* 1 = attached in DFU bootloader mode */
    uint8_t  groups;                  /* on-meter recording groups (0 or 5) */
    char     driver_name[24];         /* PEX module name, e.g. "km003c", "km001" */
    char     model[24];               /* e.g. "KM003C", "KM001C" */
    char     serial[32];              /* unique serial string */
    char     fw_ver[24];              /* firmware version string if known */
    char     hw_ver[16];              /* hardware version string if known (e.g. "2.1", "2.4") */
    uint32_t caps;                    /* METER_CAP_* */
    uint32_t v_max_mv;                /* full-scale gauge voltage in mV (e.g. 50000) */
    uint32_t i_max_ma;                /* full-scale gauge current in mA (e.g. 6000) */
    uint32_t p_max_mw;                /* full-scale gauge power in mW (e.g. 300000) */
    uint16_t rates[METER_MAX_RATES];  /* supported SPS values, 0-terminated */
    uint8_t  n_rates;
    uint8_t  n_channels;
    uint16_t watchdog_ms;             /* unresponsive timeout before reset/unload (e.g. 9000) */
    meter_channel_t channels[METER_MAX_CHANNELS];
} meter_desc_t;

/* Normalized sample record pushed by drivers into usb_meter.pex.
 * values[0..n_channels-1] correspond 1:1 to meter_desc_t.channels[]. */
typedef struct {
    uint64_t ts_us;                         /* monotonic host timestamp in us */
    uint32_t seq;                           /* meter sample sequence */
    int32_t  values[METER_MAX_CHANNELS];    /* raw scaled ints matching channel scale_num/den */
} meter_sample_t;

/* Normalized USB-PD sniffer message or bus event */
enum {
    METER_PD_EV_MSG        = 0, /* USB-PD message packet (header + DOs in data[]) */
    METER_PD_EV_ATTACH     = 1,
    METER_PD_EV_DETACH     = 2,
    METER_PD_EV_HARD_RESET = 3,
    METER_PD_EV_CABLE_RST  = 4,
    METER_PD_EV_ERROR      = 5,
    METER_PD_EV_USB_NOTE   = 6,
};

typedef struct {
    uint64_t ts_us;        /* host timestamp in us */
    uint32_t meter_ms;     /* meter-reported timestamp in ms */
    uint8_t  kind;         /* METER_PD_EV_* */
    uint8_t  sop;          /* SOP byte (0=SOP, 1=SOP', 2=SOP'', ...) */
    uint8_t  cc_pin;       /* 0=unknown, 1=CC1, 2=CC2 */
    uint8_t  tx;           /* 1=transmitted by meter/tester, 0=sniffed RX */
    uint16_t data_len;     /* raw PD bytes (<= 260 for extended) */
    uint8_t  data[64];     /* inline payload for standard/control/data PD frames */
} meter_pd_event_t;

/* Uniform control commands dispatched from usb_meter.pex -> driver PEX */
enum {
    METER_CMD_START         = 1,  /* arg0 = sps */
    METER_CMD_STOP          = 2,
    METER_CMD_SET_RATE      = 3,  /* arg0 = sps */
    METER_CMD_PD_ENABLE     = 4,  /* arg0 = 0|1 */
    METER_CMD_ENERGY_RESET  = 5,
    METER_CMD_REBOOT        = 6,  /* soft reboot meter */
    METER_CMD_READ_REGS     = 7,  /* JSON reply into out_json */
    METER_CMD_RECORD_CTRL   = 8,  /* params_json -> out_json (KM001 5-ch record/counters/cfg) */
    METER_CMD_OFFLINE_LIST  = 9,  /* list on-meter flash recordings -> out_json */
    METER_CMD_OFFLINE_READ  = 10, /* read paged chunk -> out_json */
    METER_CMD_OFFLINE_DEL   = 11, /* delete recording -> out_json */
    METER_CMD_PDTEST        = 12, /* PD trigger / monitor / e-marker -> out_json */
    METER_CMD_QCTEST        = 13, /* QC2/QC3/FCP/AFC/SCP trigger -> out_json */
    METER_CMD_DFU_START     = 14, /* start staged .mencrypt DFU flash -> out_json */
    METER_CMD_DFU_STATUS    = 15, /* query DFU flash state/progress -> out_json */
    METER_CMD_DFU_BOOT_APP  = 16, /* kick stuck bootloader back to app -> out_json */
};

typedef int (*meter_ctrl_fn)(void *ctx, uint32_t dev_id, uint32_t cmd,
                             uint32_t arg0, const char *params_json,
                             char *out_json, size_t out_cap);

/* Vtable returned by usb_meter.pex's exported `meter_coord_api()` */
typedef struct {
    uint32_t version;
    /* Register a newly initialized meter; returns dev_id (>0) or negative error. */
    int (*dev_register)(const meter_desc_t *desc, meter_ctrl_fn ctrl, void *ctrl_ctx);
    /* Unregister a detached/dead meter (flushes SD log, checks driver auto-unload). */
    void (*dev_unregister)(uint32_t dev_id, uint8_t reason);
    /* Push 1..N normalized samples (called from driver poll/callback). */
    int (*ingest_samples)(uint32_t dev_id, const meter_sample_t *samples, size_t count);
    /* Push a PD packet/event. */
    int (*ingest_pd)(uint32_t dev_id, const meter_pd_event_t *ev);
    /* Update liveness heartbeat (prevents unresponsive watchdog eviction). */
    void (*heartbeat)(uint32_t dev_id);
    /* Report active streaming state/rate/pd/energy change. */
    void (*update_state)(uint32_t dev_id, uint8_t streaming, uint16_t sps,
                         uint8_t pd_on, int64_t energy_nwh, int64_t charge_nah);
} meter_coord_vtable_t;

/* Unregister reason codes */
enum {
    METER_DETACH_UNPLUG       = 0,
    METER_DETACH_UNRESPONSIVE = 1,
    METER_DETACH_DRIVER_STOP  = 2,
    METER_DETACH_BOOTLOADER   = 3,
};
