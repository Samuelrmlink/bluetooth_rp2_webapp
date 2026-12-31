/* Scales and names match lua/profiles/pinecil.lua.
 *
 * Confirmed on the bench unit: the 56-byte layout, tip_c, setpoint_c (it
 * matched settings characteristic index 0), handle_c at room temperature,
 * tip_ohms 8.0 on the V2, and power_source 3 meaning PD.
 *
 * Still inferred, and left that way: power_source 0 DC, 1 QC, 2 PD-VBUS
 * (IronOS order, not seen on this unit); tip_uv; hall_uT; the watts divisor
 * (the iron was idle, so the /10 scale is unproven). Settings are u16 LE.
 * Live values are u32 LE. Settings index 1 (sleep temp, f6d70001) is
 * unconfirmed and is not decoded here. */
#include "pinecil_live.h"
#include <string.h>

static uint32_t u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int pinecil_decode(const uint8_t *b, size_t n, pinecil_live_t *out) {
    if (!b || !out || n < 56) { return 0; }
    uint32_t v[14];
    for (int i = 0; i < 14; i++) { v[i] = u32le(b + (size_t)i * 4); }
    memset(out, 0, sizeof *out);
    out->tip_c = v[0];
    out->setpoint_c = v[1];
    out->input_v = (double)v[2] / 10.0;
    out->handle_c = (double)v[3] / 10.0;
    out->power_pct = v[4];
    out->power_source = v[5];
    out->tip_ohms = (double)v[6] / 10.0;
    out->uptime_s = (double)v[7] / 10.0;
    out->last_move_s = (double)v[8] / 10.0;
    out->max_tip_c = v[9];
    out->tip_uv = v[10];
    out->hall_uT = v[11];
    out->mode = v[12];
    out->watts = (double)v[13] / 10.0;
    return 1;
}

const char *pinecil_mode_name(uint32_t mode) {
    switch (mode) {
    case 0: return "idle";
    case 1: return "soldering";
    case 2: return "boost";
    case 3: return "sleeping";
    case 4: return "settings";
    case 5: return "debug";
    default: return NULL;
    }
}

const char *pinecil_power_name(uint32_t source) {
    switch (source) {
    case 0: return "DC";
    case 1: return "QC";
    case 2: return "PD-VBUS";
    case 3: return "PD";
    default: return NULL;
    }
}
