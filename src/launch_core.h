#ifndef BTGW_LAUNCH_CORE_H
#define BTGW_LAUNCH_CORE_H

/*
 * Platform-neutral startup launcher core shared between RP2350 (src/launch.c)
 * and ESP32-C5/C6 (esp32c5/main/launch_esp.c):
 *   - Gate config defaults, validation, and backward-compatible JSON parsing
 *   - Hysteresis debounce and cooldown readiness FSM
 *   - Strict launch.set validator & file JSON serializer
 *   - launch.status & launch.stopped JSON formatters
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LAUNCH_PATH            "cfg/launch.json"
#define LAUNCH_FALLBACK_PATH   "cfg/pex_autostart.json"
#define LAUNCH_MAX             16
#define LAUNCH_GAP_MS          1000u

/* Unique ICMP echo IDs (distinct from ping.c 0xB750 and uplink.c 0xB7E0). */
#define LAUNCH_ICMP_ID_WIFI    0xB760u
#define LAUNCH_ICMP_ID_WG      0xB761u

/* Hysteresis, probe, and anti-flap bounds and defaults. */
#define GATE_PROBE_INT_MIN_MS  1000u
#define GATE_PROBE_INT_MAX_MS  300000u
#define GATE_PROBE_TO_MIN_MS   200u
#define GATE_PROBE_TO_MAX_MS   30000u
#define GATE_UP_MIN_MS         0u
#define GATE_UP_MAX_MS         300000u    /* 5 min */
#define GATE_DOWN_MIN_MS       1000u      /* 1 s */
#define GATE_DOWN_MAX_MS       3600000u   /* 60 min */
#define GATE_COOL_MIN_MS       0u
#define GATE_COOL_MAX_MS       3600000u   /* 60 min */

#define GATE_DEF_PROBE_INT_MS  5000u
#define GATE_DEF_PROBE_TO_MS   2000u
#define WIFI_DEF_UP_MS         5000u
#define WIFI_DEF_DOWN_MS       30000u
#define WIFI_DEF_COOL_MS       60000u
#define WG_DEF_UP_MS           5000u
#define WG_DEF_DOWN_MS         45000u
#define WG_DEF_COOL_MS         60000u

enum { LAUNCH_PROBE_WIFI = 0, LAUNCH_PROBE_WG = 1 };

typedef struct {
    char     detect[16];       /* wifi: "icmp"|"link"; wg: "icmp"|"handshake"|"uplink" */
    char     probe_ip[16];     /* "" = auto-default, or dotted-quad IPv4 */
    uint32_t probe_interval_ms;
    uint32_t probe_timeout_ms;
    uint32_t up_ms;
    uint32_t down_ms;
    uint32_t cooldown_ms;
} launch_gate_cfg_t;

typedef struct {
    launch_gate_cfg_t wifi;
    launch_gate_cfg_t wg;
} launch_gates_cfg_t;

typedef struct {
    bool     up;               /* debounced state */
    uint32_t since_ms;         /* when raw first differed from `up`; 0 = matches `up` */
} launch_gate_deb_t;

typedef struct {
    char     kind;             /* 'p' PEX, 'l' Lua */
    char     name[33];
    char     when[16];         /* "boot" | "wifi" | "wireguard" | "meshtastic" | "none" */
    bool     enabled;
    bool     stop_on_loss;
    bool     started;
    bool     armed_loss;
    uint32_t stopped_ms;
    int      src_index;        /* legacy fallback index, or -1 */
} launch_entry_t;

typedef struct {
    const char               *when;
    bool                      fallback;
    const char               *phase_name;
    const char               *reason;
    bool                      safe_mode;
    bool                      watchdog;
    bool                      gate_open;
    bool                      wifi_deb_up;
    bool                      wg_deb_up;
    bool                      wifi_raw;
    int32_t                   wifi_rtt_ms;
    bool                      wg_raw;
    int32_t                   wg_rtt_ms;
    const launch_gates_cfg_t *gates_cfg;
    bool                      now_flag;
    const launch_entry_t     *entries;
    int                       n_entries;
} launch_status_info_t;

/* Defaults & pure validators */
void     launch_gates_cfg_defaults(launch_gates_cfg_t *c);
bool     launch_known_when(const char *w);
bool     launch_known_wifi_detect(const char *d);
bool     launch_known_wg_detect(const char *d);
bool     launch_parse_ipv4(const char *s, uint8_t out[4]);
bool     launch_probe_ip_valid(const char *s);
bool     launch_loss_allowed_for(const char *w);
bool     launch_name_ok(const char *s);
bool     launch_entry_active(const launch_entry_t *e);
uint32_t launch_clamp_u32(int64_t v, uint32_t lo, uint32_t hi);

/* Debounce & entry readiness FSM */
void     launch_debounce_update(launch_gate_deb_t *d, bool raw,
                                uint32_t up_ms, uint32_t down_ms, uint32_t now);
uint32_t launch_gate_cooldown_ms(const launch_gates_cfg_t *cfg, const char *w);
bool     launch_entry_ready(const launch_entry_t *e, bool now_flag,
                            bool deb_up, bool open_for,
                            uint32_t cooldown_ms, uint32_t now);
bool     launch_has_unstarted_active(const launch_entry_t *ent, int n);
bool     launch_add_entry(launch_entry_t *ent, int *n_inout, int max_ent,
                          char kind, const char *name, const char *when,
                          bool enabled, bool stop_on_loss, int src_index);

/* JSON formatters (no pex_json dependency) */
int    launch_fmt_gates_cfg_json(char *dst, size_t cap, const launch_gates_cfg_t *c);
size_t launch_fmt_status_json(char *dst, size_t cap, const launch_status_info_t *st);
int    launch_fmt_stopped_json(char *dst, size_t cap, char kind,
                               const char *name, const char *when, const char *reason);

/* JSON parsers (require pex_json_* — compiled when CONFIG_PEX / ESP_PLATFORM) */
void launch_load_gate_cfg(const char *buf, const char *which, bool is_wg, launch_gate_cfg_t *g);
void launch_load_file_json(const char *buf, bool allow_lua,
                           char when_out[16], launch_gates_cfg_t *gcfg,
                           launch_entry_t *ent, int *n_out, int max_ent);
bool launch_parse_gates_cfg_strict(const char *json, const char *pfx,
                                   launch_gates_cfg_t *cfg, const char **err);
bool launch_build_set_file_json(const char *json, const char *pfx, bool allow_lua,
                                const launch_gates_cfg_t *cur_gcfg,
                                char *file_buf, size_t file_cap,
                                launch_gates_cfg_t *out_gcfg, const char **err);

#endif
