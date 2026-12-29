#pragma once

#include "pui_proto.h"

/* ---- Persistent Storage Keys ---- */
#define PUI_PERSIST_SETTINGS     0x0001u
#define PUI_PERSIST_HOME_DECK    0x0002u
#define PUI_PERSIST_ICON_BASE    0x1000u
#define PUI_PERSIST_ICON_SLOTS   16u     /* 0x1000..0x100F */
#define PUI_PERSIST_SCHEMA_BASE  0x2000u
#define PUI_PERSIST_SCHEMA_SLOTS 6u      /* 0x2000..0x2005 */

#if defined(PUI_HOST_TEST) || defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
#define PUI_ICON_RAM_SLOTS       8u
#define PUI_SCHEMA_RAM_SLOTS     4u
#define PUI_SCHEMA_MAX_BYTES     640u
#else
#define PUI_ICON_RAM_SLOTS       4u
#define PUI_SCHEMA_RAM_SLOTS     1u
#define PUI_SCHEMA_MAX_BYTES     520u
#endif
#define PUI_SCHEMA_FLASH_BYTES   240u
#define PUI_MAX_PENDING_ICONS    8u

typedef enum {
  PUI_XPORT_PREF_AUTO       = 0,
  PUI_XPORT_PREF_BLE        = 1,
  PUI_XPORT_PREF_APPMESSAGE = 2,
} pui_xport_pref_t;

typedef struct {
  uint8_t version;
  uint8_t xport_pref;
  uint8_t has_target_mac;
  uint8_t target_addr_type;
  uint8_t target_mac[6];
  char    target_name[20];
} pui_settings_t;

typedef struct {
  uint8_t version;
  uint8_t count;
  char    ids[PUI_MAX_HOME_WIDGETS][20];
} pui_home_pins_t;

typedef struct {
  uint32_t icon_ram_hits;
  uint32_t icon_flash_hits;
  uint32_t icon_misses;
  uint32_t icon_evictions;
  uint32_t schema_ram_hits;
  uint32_t schema_flash_hits;
  uint32_t schema_misses;
  uint32_t schema_evictions;
} pui_cache_stats_t;

void pui_cache_init(void);
void pui_cache_clear_all(void);
const pui_cache_stats_t *pui_cache_stats(void);

/* ---- Icon Cache (RAM LRU 8x72B + Flash 16x76B) ---- */
const uint8_t *pui_cache_icon_get(uint32_t hash);
void           pui_cache_icon_put(uint32_t hash, const uint8_t bits[PUI_ICON_BYTES]);
uint8_t        pui_cache_icon_ram_used(void);

/* Track missing icon hashes to batch into a single pui.icons request */
void    pui_cache_icon_mark_missing(uint32_t hash);
uint8_t pui_cache_icon_take_missing(uint32_t *out_hashes, uint8_t max_count);

/* ---- Schema Cache (RAM LRU 4x240B + Flash 6x248B) ---- */
bool     pui_cache_schema_get(const char *path, uint32_t *out_hash, char *out_json, size_t cap);
uint32_t pui_cache_schema_hash(const char *path);
void     pui_cache_schema_put(const char *path, uint32_t hash, const char *json, size_t len);
uint8_t  pui_cache_schema_ram_used(void);

/* ---- Home Deck Pin Persistence (key 0x0002) ---- */
const pui_home_pins_t *pui_cache_pins_get(void);
bool pui_cache_pins_add(const char *widget_id);
bool pui_cache_pins_remove(uint8_t idx);
bool pui_cache_pins_move(uint8_t idx, int8_t delta);
void pui_cache_pins_sync_from_home(const pui_home_t *home);

/* ---- Settings Persistence (key 0x0001) ---- */
const pui_settings_t *pui_cache_settings_get(void);
pui_settings_t       *pui_cache_settings_mut(void);
void                  pui_cache_settings_save(void);
