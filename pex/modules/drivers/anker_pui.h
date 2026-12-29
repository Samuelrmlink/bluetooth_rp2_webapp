#ifndef BTGW_ANKER_PUI_H
#define BTGW_ANKER_PUI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Anker SOLIX C1000 (A1761) Dynamic Pebble UI Provider (PUI v1)
 *
 * Portable C module shared between:
 *   - `anker.pex` (live BLE telemetry & real `anker.set` control dispatch via pex_bus_call)
 *   - Host unit tests (`test/host/pebble_ui_test.c`)
 *   - PC Pebble simulator (`tools/pui_sim_server.py`)
 *
 * Mounts `/anker` into the generic Pebble Root Tree "/", registers all 8 C1000
 * screens (mirroring pebble_ble_anker 1:1 + ForecasWatch2/WarnWeather Power Graph)
 * and 3 relocatable Home Deck widgets (`anker/soc`, `anker/power`, `anker/outputs`).
 */

#define ANKER_PUI_HIST_MAX 128u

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

typedef int (*anker_pui_bus_fn)(const char *op, const char *params,
                                char *reply, size_t cap, void *ctx);
typedef int (*anker_pui_set_fn)(const char *field, int32_t value,
                                char *err_buf, size_t err_cap, void *ctx);

typedef struct {
    anker_c1000_state_t st;
    anker_pui_bus_fn    bus_call;
    anker_pui_set_fn    set_field;
    void               *ctx;

    bool     mounted;
    uint32_t last_tree_rev;
    uint32_t last_push_ms;
    uint32_t last_hist_ms;

    uint8_t  hist_in[ANKER_PUI_HIST_MAX];
    uint8_t  hist_out[ANKER_PUI_HIST_MAX];
    uint8_t  hist_solar[ANKER_PUI_HIST_MAX];
    uint16_t hist_head;
    uint16_t hist_n;
    uint8_t  graph_mask; /* bit 0=Input, 1=Output, 2=Solar (default 0x07) */
} anker_pui_t;

void anker_pui_init(anker_pui_t *p, anker_pui_bus_fn bus_call,
                    anker_pui_set_fn set_field, void *ctx);

/* Seed realistic C1000 demo values (used by simulator & tests; never overwrites live data). */
void anker_pui_seed_demo(anker_pui_t *p);

/* Append current power readings to the 24-pt history ring (call at ~1 Hz when streaming). */
void anker_pui_record_sample(anker_pui_t *p);

/* Mount `/anker` root entry, all 8 screens, and 3 Home Deck widgets into pebble_ui.
 * Returns 0 on success or <0 if pebble_ui is not currently available. */
int anker_pui_mount_all(anker_pui_t *p);

/* Unmount `/anker` cleanly from pebble_ui (e.g. on anker stop). */
void anker_pui_unmount(anker_pui_t *p);

/* Push fresh values for all screens & widgets (values-only updates; pebble_ui
 * automatically emits patches ONLY for the active screen or pinned Home Deck widgets). */
int anker_pui_push_values(anker_pui_t *p);

/* Handle `anker.pui_act` RPC forwarded from pebble_ui when user interacts on the watch. */
int anker_pui_handle_act(anker_pui_t *p, const char *params, char *reply, size_t cap);

#endif
