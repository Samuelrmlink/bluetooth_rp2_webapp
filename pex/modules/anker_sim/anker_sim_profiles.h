/*
 * Extensible Anker Product Profile Registry for anker_sim.
 *
 * Pure C (no pex.h / hardware deps). Adding a new Anker product (e.g. SOLIX
 * F3800 Plus, C1000 Gen 2, Solarbank, Prime charger, or an unknown model)
 * only requires adding a row here — or using the runtime "GENERIC" profile
 * with custom product_type / sku / capability overrides via anker_sim.config.
 */
#ifndef ANKER_SIM_PROFILES_H
#define ANKER_SIM_PROFILES_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  ft;
    uint16_t op;
    const char *name;
} anker_sim_op_def_t;

typedef struct {
    uint8_t  tag;
    const char *name;
    uint8_t  known; /* 0 for placeholder unknown_* tags */
} anker_sim_tag_def_t;

/* Built-in telemetry builder family */
typedef enum {
    ANKER_TEL_SOLIX_PPS = 0,  /* SOLIX portable power station (C1000/F3800/F3800+/C800/C300...) */
    ANKER_TEL_PRIME_GCM = 1,  /* Anker Prime GCM charger (A2687...) */
    ANKER_TEL_MINIMAL   = 2,  /* Minimal generic status report (0xA1 selector + battery + serial) */
} anker_tel_family_t;

typedef struct {
    const char *code;             /* e.g. "A1761", "A1790P", "A1790", "A2687", "GENERIC" */
    const char *product_type;     /* 4 uppercase hex chars, e.g. "B105", "B112", "B405" */
    const char *name;             /* Display name */
    const char *default_adv_name; /* BLE GAP Local Name */
    const char *default_sku;      /* Default 4-char SKU */
    const char *serial_prefix;    /* Default simulated serial prefix */
    const char *default_fw;       /* Default simulated firmware version */
    uint8_t  adv_version;         /* 2 (modern) or 1 */
    uint8_t  capability;          /* Bit 2 (0x04) = gcm_hint */
    uint8_t  fam_gcm;             /* 0 = CBC family (SOLIX), 1 = GCM family (Prime) */
    uint8_t  tel_family;          /* anker_tel_family_t */
    uint8_t  poll_ft;             /* Default telemetry poll function_type (0x0F) */
    uint16_t poll_op;             /* Default poll request opcode (0x0040 or 0x0200) */
    uint16_t report_op;           /* Primary telemetry report opcode (0x0840 or 0x0A00) */
    uint16_t alt_report_op;       /* Secondary report opcode (e.g. 0x0300 for A2687), or 0 */
    uint16_t max_ac_charge_w;     /* Realistic simulator AC charge ceiling */
    uint16_t max_ac_out_w;        /* Realistic simulator AC output ceiling */
    uint16_t max_solar_w;         /* Realistic simulator solar input ceiling */
    const anker_sim_op_def_t  *ops;
    size_t   ops_count;
    const anker_sim_tag_def_t *report_tags;
    size_t   report_tags_count;
} anker_sim_profile_t;

/* Enumerate built-in profiles */
size_t anker_sim_profile_count(void);
const anker_sim_profile_t *anker_sim_profile_at(size_t idx);

/* Look up profile by model code ("A1761", "A1790P", "F3800+", "C1000", "GENERIC", case-insensitive) */
const anker_sim_profile_t *anker_sim_profile_by_code(const char *code);

/* Look up profile by 4-char product_type hex string ("B105", "B112", ...).
 * Returns NULL if unknown (caller can apply GENERIC with custom product_type). */
const anker_sim_profile_t *anker_sim_profile_by_pt(const char *product_type);

/* Parse 4-hex product_type string ("B112") into two bytes (0xB1, 0x12). Returns 0 on success. */
int anker_sim_parse_pt_hex(const char *pt_str, uint8_t out[2]);

/* Lookup opcode/tag names using a profile (plus shared ZX negotiation tables) */
const char *anker_sim_profile_op_name(const anker_sim_profile_t *prof,
                                      uint8_t ft, uint16_t opcode, int *known_out);
const char *anker_sim_profile_tag_name(const anker_sim_profile_t *prof,
                                       uint8_t ft, uint16_t opcode, uint8_t tag,
                                       int *known_out);

#endif /* ANKER_SIM_PROFILES_H */
