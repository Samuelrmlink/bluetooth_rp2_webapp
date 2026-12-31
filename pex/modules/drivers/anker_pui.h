#ifndef BTGW_ANKER_PUI_H
#define BTGW_ANKER_PUI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Anker Multi-Device Dynamic Pebble UI Provider (PUI v1)
 *
 * Supports any simultaneous combination of attached Anker devices:
 *   - SOLIX C1000 Power Station (A1761)
 *   - Prime 160W 3-Port GaN Wall Charger (A2687) + 6-Hour Charging History Graph
 *
 * Portable C module shared between:
 *   - `anker.pex` (live BLE telemetry, real setter dispatch & 6h history pull)
 *   - Host unit tests (`test/host/pebble_ui_test.c`)
 *   - PC Pebble simulator (`tools/pui_sim_server.py`)
 */

#define ANKER_PUI_HIST_MAX  128u
#ifndef ANKER_PUI_MAX_DEVS
#define ANKER_PUI_MAX_DEVS  4u
#endif
#define ANKER_P160_HIST_MAX 80u

enum {
    ANKER_PUI_KIND_NONE  = 0u,
    ANKER_PUI_KIND_C1000 = 1u,
    ANKER_PUI_KIND_P160  = 2u,
};

typedef struct {
    bool     connected;
    bool     streaming;
    char     state_label[16];    /* "LIVE", "IDLE", "HUNT", "CONN", "PAIR" */
    char     serial[24];
    uint32_t firmware_ver;
    uint32_t sub_pkg_ver;
    uint8_t  voltage_type;       /* 0=120V(US), 1=230V(EU) */

    uint8_t  battery_pct;
    uint8_t  battery_pct_minor;
    bool     sub_battery_present;
    uint8_t  bms_state_major;    /* 0=Standby, 1=Charging, 2=Discharging */
    int16_t  bms_temp_major_c;
    int16_t  bms_temp_minor_c;
    uint16_t remaining_tenths_h; /* e.g., 125 => 12.5h */

    uint16_t total_input_w;
    uint16_t total_output_w;
    uint16_t ac_input_w;
    uint16_t ac_output_w;
    uint16_t solar_input_w;
    uint16_t pd1_w;
    uint16_t pd2_w;
    uint16_t usb1_w;
    uint16_t usb2_w;
    uint16_t usb3_w;
    uint16_t usb4_w;
    uint16_t car1_w;

    uint8_t  pd1_state;
    uint8_t  pd2_state;
    uint8_t  usb1_state;
    uint8_t  usb2_state;
    uint8_t  usb3_state;
    uint8_t  usb4_state;
    uint8_t  car1_state;

    bool     ac_cable_plugged;
    uint8_t  charge_source_state;
    uint16_t ac_charge_power_w;  /* 100..1300 W */
    bool     ultra_fast_charging;

    bool     ac_output_enabled;
    uint16_t ac_frequency_hz;
    bool     smart_ac_output;
    uint32_t ac_countdown_s;

    bool     car_output_enabled;
    bool     car_power_saving;
    uint32_t car_countdown_s;

    bool     screen_enabled;
    uint8_t  ambient_light;      /* 0=Off, 1=Low, 2=Med, 3=High, 4=SOS */
    uint8_t  lcd_brightness;     /* 1=Low, 2=Med, 3=High */
    uint8_t  temp_unit;          /* 0=C, 1=F */
    bool     output_port_memory;
    bool     power_saving_mode;
    uint16_t device_timeout_min; /* 0,30,60,120,240,360,720,1440 */
    uint16_t screen_timeout_s;   /* 20,30,60,300,1800 */

    uint32_t fault_major;
    uint32_t fault_minor;
    uint32_t device_error_code;
} anker_c1000_state_t;

typedef struct {
    bool     connected;
    bool     streaming;
    char     state_label[16];    /* "LIVE", "IDLE", "HUNT", "CONN", "PAIR" */
    char     serial[24];
    char     addr[20];

    uint16_t total_w_tenths;     /* e.g. 874 => 87.4W */
    uint32_t total_mw;           /* sum of C1 + C2 + C3 milliwatts */
    uint16_t c1_mv;
    uint16_t c1_ma;
    uint32_t c1_mw;
    uint16_t c2_mv;
    uint16_t c2_ma;
    uint32_t c2_mw;
    uint16_t c3_mv;
    uint16_t c3_ma;
    uint32_t c3_mw;

    bool     c1_on;
    bool     c2_on;
    bool     c3_on;
    int16_t  temp_c;
    uint8_t  mode;               /* 0=AI, 1=Std, 2=Custom */
    uint8_t  backlight_pct;      /* 25..100 */
    uint8_t  screen_off;         /* 0=30s, 1=1min, 2=5min, 3=30min, 4=12h */
    bool     gyroscope;
    bool     screensaver_enabled;
    uint32_t error_code;

    bool     hist_loading;
    uint16_t hist_count;         /* 0..80 (5-min intervals = up to 6.6h) */
} anker_p160_state_t;

typedef struct {
    bool     active;
    bool     mounted;
    uint8_t  kind;               /* ANKER_PUI_KIND_C1000 or ANKER_PUI_KIND_P160 */
    char     addr[20];
    char     label[24];          /* "SOLIX C1000", "Prime 160W", or " #2" suffix */

    union {
        struct {
            anker_c1000_state_t c1000;
            /* C1000 rolling 1 Hz power history (raw Watts 0..2400W) */
            uint16_t hist_in[ANKER_PUI_HIST_MAX];
            uint16_t hist_out[ANKER_PUI_HIST_MAX];
            uint16_t hist_solar[ANKER_PUI_HIST_MAX];
            uint16_t hist_head;
            uint16_t hist_n;
            uint8_t  graph_mask;         /* bit 0=Input, 1=Output, 2=Solar (default 0x07) */
        };
        struct {
            anker_p160_state_t  p160;
            /* Prime 160W 6-hour 5-min history: index 0 = oldest, p160_hist_n-1 = newest */
            uint16_t p160_hist[4][ANKER_P160_HIST_MAX]; /* 0=Total, 1=C1, 2=C2, 3=C3 in 0.1W units */
            uint16_t p160_hist_n;
            uint8_t  p160_gmask;         /* default 0x03 = Total W + C1 W */
        };
    };

    /* Generic Y-axis scaling & per-channel line appearance */
    bool     sep_y;
    int32_t  y_min;
    int32_t  y_max;
    int32_t  ch_ymin[4];
    int32_t  ch_ymax[4];
    uint8_t  ch_style[4];
    uint8_t  ch_color[4];
} anker_pui_dev_t;

typedef int (*anker_pui_bus_fn)(const char *op, const char *params,
                                char *reply, size_t cap, void *ctx);
typedef int (*anker_pui_set_fn)(const char *field, int32_t value,
                                char *err_buf, size_t err_cap, void *ctx);
typedef int (*anker_pui_set_dev_fn)(uint8_t slot, const char *field, int32_t value,
                                    char *err_buf, size_t err_cap, void *ctx);
typedef int (*anker_pui_hist_req_fn)(uint8_t slot, void *ctx);

typedef struct {
    anker_c1000_state_t   st;    /* Legacy single-C1000 state alias (synced with devs[0]) */
    anker_pui_dev_t       devs[ANKER_PUI_MAX_DEVS];
    anker_pui_bus_fn      bus_call;
    anker_pui_set_fn      set_field;
    anker_pui_set_dev_fn  set_dev_field;
    anker_pui_hist_req_fn req_p160_hist;
    void                 *ctx;
    void                 *dev_ctx;

    bool     mounted;            /* Legacy single-C1000 mounted flag */
    bool     legacy_mode;        /* True when mounted via legacy anker_pui_mount_all() */
    bool     any_mounted;        /* True when >= 1 slot or legacy instance is mounted */
    uint32_t last_tree_rev;
    uint32_t last_push_ms;
    uint32_t last_hist_ms;

    /* Scratch buffers stored in instance (PSRAM in anker.pex; keeps .bss tiny) */
    char     tx_req[1400];
    char     tx_schema[896];
    char     tx_vals[768];
} anker_pui_t;

/* ---- Core & Legacy Single-C1000 APIs (backward compatible) ---- */

void anker_pui_init(anker_pui_t *p, anker_pui_bus_fn bus_call,
                    anker_pui_set_fn set_field, void *ctx);

/* Seed realistic C1000 demo values (used by simulator & tests; never called by anker_app.c). */
void anker_pui_seed_demo(anker_pui_t *p);

/* Append current C1000 slot-0 power readings to rolling history ring. */
void anker_pui_record_sample(anker_pui_t *p);

/* Legacy mount of `/anker` + 9 screens + 3 Home Deck widgets (`soc`, `power`, `outputs`). */
int anker_pui_mount_all(anker_pui_t *p);

/* Unmount legacy `/anker` and all active multi-device slots cleanly from pebble_ui. */
void anker_pui_unmount(anker_pui_t *p);

/* Push fresh values for legacy `/anker` (or all mounted slots if not in legacy mode). */
int anker_pui_push_values(anker_pui_t *p);

/* Handle `anker.pui_act` RPC forwarded from pebble_ui when user interacts on the watch. */
int anker_pui_handle_act(anker_pui_t *p, const char *params, char *reply, size_t cap);

/* ---- Multi-Device & Prime 160W (A2687) APIs ---- */

void anker_pui_set_dev_callbacks(anker_pui_t *p, anker_pui_set_dev_fn set_dev_fn,
                                 anker_pui_hist_req_fn hist_req_fn, void *dev_ctx);

void anker_pui_slot_configure(anker_pui_t *p, uint8_t slot, uint8_t kind,
                              const char *addr, const char *label);

int  anker_pui_slot_mount(anker_pui_t *p, uint8_t slot);
void anker_pui_slot_unmount(anker_pui_t *p, uint8_t slot);
int  anker_pui_slot_push_values(anker_pui_t *p, uint8_t slot);
void anker_pui_slot_record_sample(anker_pui_t *p, uint8_t slot);

/* Decode & store Prime 160W 12-byte history records (c1_mv,c1_ma,c2_mv,c2_ma,c3_mv,c3_ma LE u16;
 * 0xFFFF = disconnected/0W) into all 4 channels (Total, C1, C2, C3; quantized 0..255 over 0..160W). */
void anker_pui_feed_p160_hist(anker_pui_t *p, uint8_t slot,
                              const uint8_t *raw12_recs, uint16_t n_recs,
                              bool is_first_chunk, bool is_done);

/* Seed realistic Prime 160W demo telemetry + 73-point (6h) history (simulator/tests ONLY). */
void anker_pui_seed_p160_demo(anker_pui_t *p, uint8_t slot);

#endif
