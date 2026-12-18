#ifndef C5_LAUNCH_ESP_H
#define C5_LAUNCH_ESP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Multi-layer startup launcher for ESP32-C5 / ESP32-C6 (cfg/launch.json).
 *
 * Implements the same cfg/launch.json schema, per-entry triggers ("boot",
 * "wifi", "wireguard", "meshtastic", "none"), configurable gates_cfg with
 * non-blocking lwIP ICMP echo probing, connect debounce / disconnect grace /
 * restart cooldown hysteresis, and per-module stop_on_loss as src/launch.{h,c}
 * so web/js/settings/startup.js works identically on ESP32 targets.
 */

typedef struct {
    int  (*start_pex)(const char *name);
    int  (*stop_unload_pex)(const char *name);
    bool (*is_loaded_pex)(const char *name);
    bool (*wifi_link_up)(uint32_t *gw_ip_be_out);
} launch_esp_ops_t;

void   launch_esp_init(const launch_esp_ops_t *ops);
void   launch_esp_poll(void);
void   launch_esp_now(void);
size_t launch_esp_status_json(char *dst, size_t cap);
int    launch_esp_set_json(const char *frame, char *dst, size_t cap, const char **err);
bool   launch_esp_wifi_up(void);

#endif
