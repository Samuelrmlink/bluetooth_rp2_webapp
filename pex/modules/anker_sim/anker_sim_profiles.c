/*
 * Extensible Anker Product Profile Registry for anker_sim.
 */
#include "anker_sim_profiles.h"
#include <string.h>

static int eq_ci(const char *a, const char *b) {
    if (!a || !b) { return 0; }
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'a' && ca <= 'z') { ca = (unsigned char)(ca - 32); }
        if (cb >= 'a' && cb <= 'z') { cb = (unsigned char)(cb - 32); }
        if (ca != cb) { return 0; }
    }
    return *a == 0 && *b == 0;
}

static int hex_nib(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

int anker_sim_parse_pt_hex(const char *pt_str, uint8_t out[2]) {
    if (!pt_str || !out || strlen(pt_str) != 4) { return -1; }
    int n0 = hex_nib(pt_str[0]), n1 = hex_nib(pt_str[1]);
    int n2 = hex_nib(pt_str[2]), n3 = hex_nib(pt_str[3]);
    if (n0 < 0 || n1 < 0 || n2 < 0 || n3 < 0) { return -1; }
    out[0] = (uint8_t)((n0 << 4) | n1);
    out[1] = (uint8_t)((n2 << 4) | n3);
    return 0;
}

/* ---- Shared ZX / Negotiation Opcodes (ft = 0x01, all Anker products) ---- */
static const anker_sim_op_def_t ZX_OPS[] = {
    { 0x01, 0x0001, "neg_hello" },
    { 0x01, 0x0801, "neg_hello_rsp" },
    { 0x01, 0x0003, "neg_caps" },
    { 0x01, 0x0803, "neg_caps_rsp" },
    { 0x01, 0x0005, "neg_params" },
    { 0x01, 0x0805, "neg_params_rsp" },
    { 0x01, 0x0021, "ecdh_pubkey" },
    { 0x01, 0x0821, "ecdh_pubkey_rsp" },
    { 0x01, 0x0022, "gcm_time_proof" },
    { 0x01, 0x0822, "gcm_time_proof_rsp" },
    { 0x01, 0x0027, "auth_user_id" },
    { 0x01, 0x0827, "auth_user_id_rsp" },
    { 0x01, 0x0029, "device_info" },
    { 0x01, 0x0829, "device_info_rsp" },
    { 0x0F, 0x0030, "bind_user_id" },
    { 0x0F, 0x0830, "bind_user_id_rsp" },
};

/* ---- SOLIX Portable Power Station Shared Baseline Opcodes (C1000 / F3800 / C800...) ---- */
static const anker_sim_op_def_t SOLIX_PPS_OPS[] = {
    { 0x0F, 0x0040, "pps_poll_status" },
    { 0x0F, 0x0840, "pps_status_report" },
    { 0x0F, 0x0402, "pps_live_report" },
    { 0x0F, 0x0041, "get_countdown_timers" },
    { 0x0F, 0x0841, "get_countdown_timers_rsp" },
    { 0x0F, 0x0042, "set_ac_countdown_s" },
    { 0x0F, 0x0842, "set_ac_countdown_s_rsp" },
    { 0x0F, 0x0043, "set_car_countdown_s" },
    { 0x0F, 0x0843, "set_car_countdown_s_rsp" },
    { 0x0F, 0x0044, "set_ac_charge_power_w" },
    { 0x0F, 0x0844, "set_ac_charge_power_w_rsp" },
    { 0x0F, 0x0045, "set_device_timeout_min" },
    { 0x0F, 0x0845, "set_device_timeout_min_rsp" },
    { 0x0F, 0x0046, "set_screen_timeout_s" },
    { 0x0F, 0x0846, "set_screen_timeout_s_rsp" },
    { 0x0F, 0x004A, "set_ac_output_enabled" },
    { 0x0F, 0x084A, "set_ac_output_enabled_rsp" },
    { 0x0F, 0x004B, "set_car_output_enabled" },
    { 0x0F, 0x084B, "set_car_output_enabled_rsp" },
    { 0x0F, 0x004C, "set_lcd_brightness" },
    { 0x0F, 0x084C, "set_lcd_brightness_rsp" },
    { 0x0F, 0x004F, "set_ambient_light" },
    { 0x0F, 0x084F, "set_ambient_light_rsp" },
    { 0x0F, 0x0050, "set_temp_unit" },
    { 0x0F, 0x0850, "set_temp_unit_rsp" },
    { 0x0F, 0x0052, "set_screen_enabled" },
    { 0x0F, 0x0852, "set_screen_enabled_rsp" },
    { 0x0F, 0x0059, "wifi_page_state" },
    { 0x0F, 0x0859, "wifi_page_state_rsp" },
    { 0x0F, 0x005E, "set_ultra_fast_charging" },
    { 0x0F, 0x085E, "set_ultra_fast_charging_rsp" },
    { 0x0F, 0x0076, "set_car_power_saving" },
    { 0x0F, 0x0876, "set_car_power_saving_rsp" },
    { 0x0F, 0x0077, "set_smart_ac_output" },
    { 0x0F, 0x0877, "set_smart_ac_output_rsp" },
    { 0x0F, 0x0079, "set_output_port_memory" },
    { 0x0F, 0x0879, "set_output_port_memory_rsp" },
};

/* ---- SOLIX F3800 / F3800+ Baseline Opcodes ----
 * Intentionally keeps only the baseline poll & common switches marked known so
 * F3800+-specific APIs (240V split-phase, NEMA 14-50 / L14-30, Home Power Panel,
 * generator input, backup reserve, TOU schedules, expansion packs, etc.) are
 * immediately highlighted as [NEW OP] during MITM / ADB discovery! */
static const anker_sim_op_def_t SOLIX_F3800_OPS[] = {
    { 0x0F, 0x0040, "pps_poll_status" },
    { 0x0F, 0x0840, "pps_status_report" },
    { 0x0F, 0x0044, "set_ac_charge_power_w" },
    { 0x0F, 0x0844, "set_ac_charge_power_w_rsp" },
    { 0x0F, 0x004A, "set_ac_output_enabled" },
    { 0x0F, 0x084A, "set_ac_output_enabled_rsp" },
    { 0x0F, 0x004B, "set_car_output_enabled" },
    { 0x0F, 0x084B, "set_car_output_enabled_rsp" },
};

/* ---- Anker Prime A2687 (GCM) Known Opcodes ---- */
static const anker_sim_op_def_t PRIME_A2687_OPS[] = {
    { 0x0F, 0x0200, "prime_poll_status" },
    { 0x0F, 0x0A00, "prime_status_report" },
    { 0x11, 0x0300, "prime_live_report" },
    { 0x11, 0x0A00, "prime_status_report" },
    { 0x0F, 0x0202, "set_language" },
    { 0x0F, 0x0A02, "set_language_rsp" },
    { 0x0F, 0x0203, "set_screen_off" },
    { 0x0F, 0x0A03, "set_screen_off_rsp" },
    { 0x0F, 0x0204, "set_backlight_pct" },
    { 0x0F, 0x0A04, "set_backlight_pct_rsp" },
    { 0x0F, 0x0205, "set_fixed_allocation" },
    { 0x0F, 0x0A05, "set_fixed_allocation_rsp" },
    { 0x0F, 0x0206, "set_charging_protocol" },
    { 0x0F, 0x0A06, "set_charging_protocol_rsp" },
    { 0x0F, 0x0207, "set_port_power" },
    { 0x0F, 0x0A07, "set_port_power_rsp" },
    { 0x0F, 0x0209, "set_port_timer" },
    { 0x0F, 0x0A09, "set_port_timer_rsp" },
    { 0x0F, 0x020A, "bind_region" },
    { 0x0F, 0x0A0A, "bind_region_rsp" },
    { 0x0F, 0x020B, "set_direction" },
    { 0x0F, 0x0A0B, "set_direction_rsp" },
    { 0x0F, 0x020C, "get_history" },
    { 0x0F, 0x0A0C, "get_history_rsp" },
    { 0x0F, 0x020D, "set_gyroscope" },
    { 0x0F, 0x0A0D, "set_gyroscope_rsp" },
    { 0x0F, 0x021D, "set_protocols" },
    { 0x0F, 0x0A1D, "set_protocols_rsp" },
    { 0x0F, 0x021F, "set_screensaver_enabled" },
    { 0x0F, 0x0A1F, "set_screensaver_enabled_rsp" },
};

/* ---- SOLIX C1000 (A1761) Telemetry Report Tags (0x0840) ---- */
static const anker_sim_tag_def_t TAGS_A1761[] = {
    { 0xa1, "selector", 1 },
    { 0xa2, "ac_countdown_s", 1 },
    { 0xa3, "car_countdown_s", 1 },
    { 0xa4, "remaining_time_h", 1 },
    { 0xa5, "ac_input_power_w", 1 },
    { 0xa6, "ac_output_power_w", 1 },
    { 0xa7, "pd1_output_power_w", 1 },
    { 0xa8, "pd2_output_power_w", 1 },
    { 0xa9, "usb1_output_power_w", 1 },
    { 0xaa, "usb2_output_power_w", 1 },
    { 0xab, "usb3_output_power_w", 1 },
    { 0xac, "usb4_output_power_w", 1 },
    { 0xad, "car1_output_power_w", 1 },
    { 0xae, "solar_input_power_w", 1 },
    { 0xaf, "total_input_power_w", 1 },
    { 0xb0, "total_output_power_w", 1 },
    { 0xb1, "unknown_b1", 0 },
    { 0xb2, "ac_cable_plugged", 1 },
    { 0xb3, "unknown_b3", 0 },
    { 0xb4, "unknown_b4", 0 },
    { 0xb5, "unknown_b5", 0 },
    { 0xb6, "unknown_b6", 0 },
    { 0xb7, "unknown_b7", 0 },
    { 0xb8, "unknown_b8", 0 },
    { 0xb9, "sub_package_version", 1 },
    { 0xba, "firmware_version", 1 },
    { 0xbb, "unknown_bb", 0 },
    { 0xbc, "charge_source_state", 1 },
    { 0xbd, "bms_temp_major_c", 1 },
    { 0xbe, "bms_temp_minor_c", 1 },
    { 0xbf, "bms_state_major", 1 },
    { 0xc0, "bms_state_minor", 1 },
    { 0xc1, "battery_pct", 1 },
    { 0xc2, "battery_pct_minor", 1 },
    { 0xc3, "unknown_c3", 0 },
    { 0xc4, "unknown_c4", 0 },
    { 0xc5, "sub_battery_present", 1 },
    { 0xc6, "pd1_work_state", 1 },
    { 0xc7, "pd2_work_state", 1 },
    { 0xc8, "usb1_work_state", 1 },
    { 0xc9, "usb2_work_state", 1 },
    { 0xca, "usb3_work_state", 1 },
    { 0xcb, "usb4_work_state", 1 },
    { 0xcc, "car1_work_state", 1 },
    { 0xcd, "fault_minor", 1 },
    { 0xce, "device_error_code", 1 },
    { 0xcf, "fault_major", 1 },
    { 0xd0, "serial_number", 1 },
    { 0xd1, "ac_charge_power_w", 1 },
    { 0xd2, "device_timeout_min", 1 },
    { 0xd3, "screen_timeout_s", 1 },
    { 0xd4, "inverter_wait_time", 1 },
    { 0xd5, "work_limits_major", 1 },
    { 0xd6, "work_limits_minor", 1 },
    { 0xd7, "ac_output_enabled", 1 },
    { 0xd8, "car_output_enabled", 1 },
    { 0xd9, "lcd_brightness", 1 },
    { 0xda, "ac_frequency_hz", 1 },
    { 0xdb, "power_saving_mode", 1 },
    { 0xdc, "ambient_light", 1 },
    { 0xdd, "temp_unit", 1 },
    { 0xde, "screen_enabled", 1 },
    { 0xe3, "unknown_e3", 0 },
    { 0xe5, "ultra_fast_charging", 1 },
    { 0xf7, "memory_port_bits", 1 },
    { 0xf8, "capability_block", 1 },
    { 0xf9, "voltage_type", 1 },
    { 0xfd, "sub_package", 1 },
    { 0xfe, "epoch", 1 },
};

/* ---- Anker Prime A2687 Telemetry Tags ---- */
static const anker_sim_tag_def_t TAGS_A2687[] = {
    { 0xa1, "selector", 1 },
    { 0xa2, "package_version", 1 },
    { 0xa3, "support_function", 1 },
    { 0xa4, "error_code", 1 },
    { 0xa5, "c1_power", 1 },
    { 0xa6, "c2_power", 1 },
    { 0xa7, "c3_power", 1 },
    { 0xa8, "screen_off", 1 },
    { 0xa9, "backlight_pct", 1 },
    { 0xaa, "charging_protocol", 1 },
    { 0xab, "custom_power", 1 },
    { 0xac, "c1_control", 1 },
    { 0xad, "c2_control", 1 },
    { 0xae, "c3_control", 1 },
    { 0xaf, "direction", 1 },
    { 0xb0, "language", 1 },
    { 0xb1, "fixed_allocation", 1 },
    { 0xb2, "gyroscope", 1 },
    { 0xb3, "custom_mode_number", 1 },
    { 0xb4, "identify_device", 1 },
    { 0xb5, "connected_device", 1 },
    { 0xe0, "ability_info", 1 },
    { 0xe1, "screensaver", 1 },
    { 0xfe, "epoch", 1 },
};

/* ---- Product Profile Table ---- */
static const anker_sim_profile_t PROFILES[] = {
    {
        .code = "A1761", .product_type = "B105",
        .name = "SOLIX C1000(X) Portable Power Station",
        .default_adv_name = "SOLIX C1000",
        .default_sku = "5YX ", .serial_prefix = "A1761SIM", .default_fw = "v1.5.2",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1300, .max_ac_out_w = 1800, .max_solar_w = 600,
        .ops = SOLIX_PPS_OPS, .ops_count = sizeof SOLIX_PPS_OPS / sizeof SOLIX_PPS_OPS[0],
        .report_tags = TAGS_A1761, .report_tags_count = sizeof TAGS_A1761 / sizeof TAGS_A1761[0],
    },
    {
        .code = "A1790P", .product_type = "B112",
        .name = "SOLIX F3800 Plus Portable Power Station",
        .default_adv_name = "SOLIX F3800 Plus",
        .default_sku = "A179", .serial_prefix = "A1790PSIM", .default_fw = "v2.0.1",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 3600, .max_ac_out_w = 6000, .max_solar_w = 3200,
        .ops = SOLIX_F3800_OPS, .ops_count = sizeof SOLIX_F3800_OPS / sizeof SOLIX_F3800_OPS[0],
        .report_tags = NULL, .report_tags_count = 0, /* Flag all F3800+ tags for discovery */
    },
    {
        .code = "A1790", .product_type = "B106",
        .name = "SOLIX F3800 Portable Power Station",
        .default_adv_name = "SOLIX F3800",
        .default_sku = "A179", .serial_prefix = "A1790SIM", .default_fw = "v1.8.0",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1800, .max_ac_out_w = 6000, .max_solar_w = 2400,
        .ops = SOLIX_F3800_OPS, .ops_count = sizeof SOLIX_F3800_OPS / sizeof SOLIX_F3800_OPS[0],
        .report_tags = NULL, .report_tags_count = 0,
    },
    {
        .code = "A1763", .product_type = "B118",
        .name = "SOLIX C1000(X) Gen 2 Portable Power Station",
        .default_adv_name = "SOLIX C1000 Gen 2",
        .default_sku = "5YX ", .serial_prefix = "A1763SIM", .default_fw = "v1.0.5",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1600, .max_ac_out_w = 2000, .max_solar_w = 600,
        .ops = SOLIX_PPS_OPS, .ops_count = sizeof SOLIX_PPS_OPS / sizeof SOLIX_PPS_OPS[0],
        .report_tags = TAGS_A1761, .report_tags_count = sizeof TAGS_A1761 / sizeof TAGS_A1761[0],
    },
    {
        .code = "A1782", .product_type = "B110",
        .name = "SOLIX F3000 Portable Power Station",
        .default_adv_name = "SOLIX F3000",
        .default_sku = "A178", .serial_prefix = "A1782SIM", .default_fw = "v1.2.0",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1800, .max_ac_out_w = 3600, .max_solar_w = 2400,
        .ops = SOLIX_F3800_OPS, .ops_count = sizeof SOLIX_F3800_OPS / sizeof SOLIX_F3800_OPS[0],
        .report_tags = NULL, .report_tags_count = 0,
    },
    {
        .code = "A1781", .product_type = "B101",
        .name = "SOLIX F2600 Portable Power Station",
        .default_adv_name = "SOLIX F2600",
        .default_sku = "A178", .serial_prefix = "A1781SIM", .default_fw = "v1.4.0",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1440, .max_ac_out_w = 2400, .max_solar_w = 1000,
        .ops = SOLIX_PPS_OPS, .ops_count = sizeof SOLIX_PPS_OPS / sizeof SOLIX_PPS_OPS[0],
        .report_tags = TAGS_A1761, .report_tags_count = sizeof TAGS_A1761 / sizeof TAGS_A1761[0],
    },
    {
        .code = "A1753", .product_type = "B103",
        .name = "SOLIX C800(P/X) Portable Power Station",
        .default_adv_name = "SOLIX C800",
        .default_sku = "5XG ", .serial_prefix = "A1753SIM", .default_fw = "v1.3.0",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1100, .max_ac_out_w = 1200, .max_solar_w = 300,
        .ops = SOLIX_PPS_OPS, .ops_count = sizeof SOLIX_PPS_OPS / sizeof SOLIX_PPS_OPS[0],
        .report_tags = TAGS_A1761, .report_tags_count = sizeof TAGS_A1761 / sizeof TAGS_A1761[0],
    },
    {
        .code = "A1722", .product_type = "B109",
        .name = "SOLIX C300(X) AC Portable Power Station",
        .default_adv_name = "SOLIX C300",
        .default_sku = "A172", .serial_prefix = "A1722SIM", .default_fw = "v1.1.0",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 330, .max_ac_out_w = 300, .max_solar_w = 100,
        .ops = SOLIX_PPS_OPS, .ops_count = sizeof SOLIX_PPS_OPS / sizeof SOLIX_PPS_OPS[0],
        .report_tags = NULL, .report_tags_count = 0,
    },
    {
        .code = "A17C1", .product_type = "B006",
        .name = "SOLIX Solarbank 2 E1600 Pro",
        .default_adv_name = "Solarbank 2 Pro",
        .default_sku = "A17C", .serial_prefix = "A17C1SIM", .default_fw = "v1.0.8",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 1000, .max_ac_out_w = 1000, .max_solar_w = 2400,
        .ops = NULL, .ops_count = 0,
        .report_tags = NULL, .report_tags_count = 0,
    },
    {
        .code = "A17A4", .product_type = "B116",
        .name = "SOLIX Everfrost 2 40L Powered Cooler",
        .default_adv_name = "SOLIX Everfrost 2",
        .default_sku = "A17A", .serial_prefix = "A17A4SIM", .default_fw = "v1.0.2",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_MINIMAL,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 100, .max_ac_out_w = 100, .max_solar_w = 100,
        .ops = NULL, .ops_count = 0,
        .report_tags = NULL, .report_tags_count = 0,
    },
    {
        .code = "A2687", .product_type = "B405",
        .name = "Anker Prime 160W 3-Port GaN Charger",
        .default_adv_name = "Anker Prime 160W",
        .default_sku = "DJW6", .serial_prefix = "A2687SIM", .default_fw = "1.6.0.6",
        .adv_version = 2, .capability = 0x04, .fam_gcm = 1,
        .tel_family = ANKER_TEL_PRIME_GCM,
        .poll_ft = 0x0F, .poll_op = 0x0200, .report_op = 0x0A00, .alt_report_op = 0x0300,
        .max_ac_charge_w = 160, .max_ac_out_w = 160, .max_solar_w = 0,
        .ops = PRIME_A2687_OPS, .ops_count = sizeof PRIME_A2687_OPS / sizeof PRIME_A2687_OPS[0],
        .report_tags = TAGS_A2687, .report_tags_count = sizeof TAGS_A2687 / sizeof TAGS_A2687[0],
    },
    {
        .code = "GENERIC", .product_type = "B105",
        .name = "Custom / Generic Anker Product (Discovery Mode)",
        .default_adv_name = "Anker SOLIX",
        .default_sku = "ANKR", .serial_prefix = "ANKRSIM", .default_fw = "v1.0.0",
        .adv_version = 2, .capability = 0x00, .fam_gcm = 0,
        .tel_family = ANKER_TEL_SOLIX_PPS,
        .poll_ft = 0x0F, .poll_op = 0x0040, .report_op = 0x0840, .alt_report_op = 0,
        .max_ac_charge_w = 3600, .max_ac_out_w = 6000, .max_solar_w = 3200,
        .ops = NULL, .ops_count = 0, /* Flag ALL non-ZX opcodes as [NEW OP] */
        .report_tags = NULL, .report_tags_count = 0,
    },
};

size_t anker_sim_profile_count(void) {
    return sizeof PROFILES / sizeof PROFILES[0];
}

const anker_sim_profile_t *anker_sim_profile_at(size_t idx) {
    if (idx >= anker_sim_profile_count()) { return NULL; }
    return &PROFILES[idx];
}

const anker_sim_profile_t *anker_sim_profile_by_code(const char *code) {
    if (!code || !code[0]) { return &PROFILES[0]; }
    /* Friendly aliases */
    if (eq_ci(code, "C1000") || eq_ci(code, "C1000X")) { code = "A1761"; }
    else if (eq_ci(code, "C1000G2") || eq_ci(code, "C1000_GEN2")) { code = "A1763"; }
    else if (eq_ci(code, "F3800+") || eq_ci(code, "F3800P") || eq_ci(code, "F3800_PLUS")) { code = "A1790P"; }
    else if (eq_ci(code, "F3800")) { code = "A1790"; }
    else if (eq_ci(code, "F3000")) { code = "A1782"; }
    else if (eq_ci(code, "F2600")) { code = "A1781"; }
    else if (eq_ci(code, "C800") || eq_ci(code, "C800X")) { code = "A1753"; }
    else if (eq_ci(code, "C300") || eq_ci(code, "C300X")) { code = "A1722"; }
    else if (eq_ci(code, "SOLARBANK2") || eq_ci(code, "E1600PRO")) { code = "A17C1"; }
    else if (eq_ci(code, "EVERFROST2")) { code = "A17A4"; }
    else if (eq_ci(code, "PRIME160")) { code = "A2687"; }
    else if (eq_ci(code, "CUSTOM")) { code = "GENERIC"; }

    for (size_t i = 0; i < anker_sim_profile_count(); i++) {
        if (eq_ci(PROFILES[i].code, code) || eq_ci(PROFILES[i].product_type, code)) {
            return &PROFILES[i];
        }
    }
    return NULL;
}

const anker_sim_profile_t *anker_sim_profile_by_pt(const char *product_type) {
    if (!product_type || !product_type[0]) { return NULL; }
    for (size_t i = 0; i < anker_sim_profile_count(); i++) {
        if (eq_ci(PROFILES[i].code, "GENERIC")) { continue; }
        if (eq_ci(PROFILES[i].product_type, product_type)) {
            return &PROFILES[i];
        }
    }
    return NULL;
}

const char *anker_sim_profile_op_name(const anker_sim_profile_t *prof,
                                      uint8_t ft, uint16_t opcode, int *known_out) {
    for (size_t i = 0; i < sizeof ZX_OPS / sizeof ZX_OPS[0]; i++) {
        if (ZX_OPS[i].ft == ft && ZX_OPS[i].op == opcode) {
            if (known_out) { *known_out = 1; }
            return ZX_OPS[i].name;
        }
    }
    if (prof && prof->ops) {
        for (size_t i = 0; i < prof->ops_count; i++) {
            if (prof->ops[i].ft == ft && prof->ops[i].op == opcode) {
                if (known_out) { *known_out = 1; }
                return prof->ops[i].name;
            }
        }
    }
    if (known_out) { *known_out = 0; }
    return "unknown";
}

const char *anker_sim_profile_tag_name(const anker_sim_profile_t *prof,
                                       uint8_t ft, uint16_t opcode, uint8_t tag,
                                       int *known_out) {
    if (ft == 0x01) {
        if (opcode == 0x0021 || opcode == 0x0821) {
            if (tag == 0xa1) { if (known_out) *known_out = 1; return "pubkey"; }
        } else if (opcode == 0x0829) {
            if (tag == 0xa2) { if (known_out) *known_out = 1; return "chip"; }
            if (tag == 0xa3) { if (known_out) *known_out = 1; return "fw_ver"; }
            if (tag == 0xa4) { if (known_out) *known_out = 1; return "serial"; }
        } else if (opcode == 0x0027) {
            if (tag == 0xa1) { if (known_out) *known_out = 1; return "epoch"; }
            if (tag == 0xa2) { if (known_out) *known_out = 1; return "user_id"; }
        } else if (opcode == 0x0001) {
            if (tag == 0xa1) { if (known_out) *known_out = 1; return "epoch"; }
            if (tag == 0xa2) { if (known_out) *known_out = 1; return "client_id"; }
        }
        if (tag == 0xa1 || tag == 0xfe) {
            if (known_out) { *known_out = 1; }
            return "epoch";
        }
        if (known_out) { *known_out = 0; }
        return NULL;
    }

    if (prof && prof->report_tags &&
        (opcode == prof->report_op || (prof->alt_report_op && opcode == prof->alt_report_op))) {
        for (size_t i = 0; i < prof->report_tags_count; i++) {
            if (prof->report_tags[i].tag == tag) {
                if (known_out) { *known_out = prof->report_tags[i].known; }
                return prof->report_tags[i].name;
            }
        }
        if (known_out) { *known_out = 0; }
        return NULL;
    }

    if (tag == 0xa1) { if (known_out) *known_out = 1; return "selector"; }
    if (tag == 0xfe) { if (known_out) *known_out = 1; return "epoch"; }
    if (tag == 0xa2 && prof && prof->ops) {
        /* Only mark 0xa2 known on known setter opcodes */
        int ok = 0;
        (void)anker_sim_profile_op_name(prof, ft, opcode, &ok);
        if (ok) {
            if (known_out) { *known_out = 1; }
            return "value";
        }
    }
    if (known_out) { *known_out = 0; }
    return NULL;
}
