#include "pui_cache.h"
#include <string.h>

#ifdef PUI_HOST_TEST
/* In-memory simulated Pebble persist flash (max 256 bytes per key) */
#define HOST_PERSIST_MAX_KEYS 32
typedef struct {
  uint32_t key;
  uint16_t len;
  bool     used;
  uint8_t  data[256];
} host_kv_t;
static host_kv_t s_host_kv[HOST_PERSIST_MAX_KEYS];

static bool p_exists(uint32_t key) {
  for (int i = 0; i < HOST_PERSIST_MAX_KEYS; i++) {
    if (s_host_kv[i].used && s_host_kv[i].key == key) return true;
  }
  return false;
}
static int p_read(uint32_t key, void *buf, size_t len) {
  for (int i = 0; i < HOST_PERSIST_MAX_KEYS; i++) {
    if (s_host_kv[i].used && s_host_kv[i].key == key) {
      size_t n = s_host_kv[i].len < len ? s_host_kv[i].len : len;
      memcpy(buf, s_host_kv[i].data, n);
      return (int)n;
    }
  }
  return -1;
}
static int p_write(uint32_t key, const void *buf, size_t len) {
  if (len > 256) return -1;
  int free_idx = -1;
  for (int i = 0; i < HOST_PERSIST_MAX_KEYS; i++) {
    if (s_host_kv[i].used && s_host_kv[i].key == key) {
      memcpy(s_host_kv[i].data, buf, len);
      s_host_kv[i].len = (uint16_t)len;
      return (int)len;
    }
    if (!s_host_kv[i].used && free_idx < 0) free_idx = i;
  }
  if (free_idx < 0) return -1;
  s_host_kv[free_idx].used = true;
  s_host_kv[free_idx].key = key;
  s_host_kv[free_idx].len = (uint16_t)len;
  memcpy(s_host_kv[free_idx].data, buf, len);
  return (int)len;
}
static void p_delete(uint32_t key) {
  for (int i = 0; i < HOST_PERSIST_MAX_KEYS; i++) {
    if (s_host_kv[i].used && s_host_kv[i].key == key) {
      s_host_kv[i].used = false;
    }
  }
}
#else
#include <pebble.h>
static bool p_exists(uint32_t key) { return persist_exists(key); }
static int  p_read(uint32_t key, void *buf, size_t len) { return persist_read_data(key, buf, len); }
static int  p_write(uint32_t key, const void *buf, size_t len) { return persist_write_data(key, buf, len); }
static void p_delete(uint32_t key) { persist_delete(key); }
#endif

/* ---- Packed Flash Records (each <= 256B PERSIST_DATA_MAX_LENGTH) ---- */
typedef struct {
  uint32_t hash;
  uint8_t  bits[PUI_ICON_BYTES];
} icon_flash_rec_t; /* 76 bytes */

typedef struct {
  uint32_t path_hash;
  uint32_t schema_hash;
  uint16_t len;
  char     json[PUI_SCHEMA_FLASH_BYTES];
} schema_flash_rec_t; /* 250 bytes */

/* ---- RAM LRU Slots ---- */
typedef struct {
  bool     used;
  uint32_t hash;
  uint32_t lru;
  uint8_t  bits[PUI_ICON_BYTES];
} icon_ram_slot_t;

typedef struct {
  bool     used;
  uint32_t path_hash;
  uint32_t schema_hash;
  uint32_t lru;
  uint16_t len;
  char     json[PUI_SCHEMA_MAX_BYTES + 1];
} schema_ram_slot_t;

static icon_ram_slot_t   s_icon_ram[PUI_ICON_RAM_SLOTS];
static schema_ram_slot_t s_schema_ram[PUI_SCHEMA_RAM_SLOTS];
static schema_flash_rec_t s_schema_flash_tmp;
static icon_flash_rec_t   s_icon_flash_tmp;
static uint32_t          s_lru_clock;
static pui_cache_stats_t s_stats;
static pui_settings_t    s_settings;
static pui_home_pins_t   s_pins;

static uint32_t s_missing_icons[PUI_MAX_PENDING_ICONS];
static uint8_t  s_missing_count;

void pui_cache_init(void) {
  memset(s_icon_ram, 0, sizeof(s_icon_ram));
  memset(s_schema_ram, 0, sizeof(s_schema_ram));
  memset(&s_stats, 0, sizeof(s_stats));
  memset(s_missing_icons, 0, sizeof(s_missing_icons));
  s_missing_count = 0;
  s_lru_clock = 1;

  memset(&s_settings, 0, sizeof(s_settings));
  s_settings.version = 1;
  s_settings.xport_pref = PUI_XPORT_PREF_AUTO;
  if (p_exists(PUI_PERSIST_SETTINGS)) {
    pui_settings_t tmp;
    if (p_read(PUI_PERSIST_SETTINGS, &tmp, sizeof(tmp)) == (int)sizeof(tmp) &&
        tmp.version == 1) {
      s_settings = tmp;
    }
  }

  memset(&s_pins, 0, sizeof(s_pins));
  s_pins.version = 1;
  if (p_exists(PUI_PERSIST_HOME_DECK)) {
    pui_home_pins_t tmp;
    if (p_read(PUI_PERSIST_HOME_DECK, &tmp, sizeof(tmp)) == (int)sizeof(tmp) &&
        tmp.version == 1 && tmp.count <= PUI_MAX_HOME_WIDGETS) {
      s_pins = tmp;
    }
  }
}

void pui_cache_clear_all(void) {
  memset(s_icon_ram, 0, sizeof(s_icon_ram));
  memset(s_schema_ram, 0, sizeof(s_schema_ram));
  memset(&s_stats, 0, sizeof(s_stats));
  s_missing_count = 0;
  for (uint32_t i = 0; i < PUI_PERSIST_ICON_SLOTS; i++) {
    p_delete(PUI_PERSIST_ICON_BASE + i);
  }
  for (uint32_t i = 0; i < PUI_PERSIST_SCHEMA_SLOTS; i++) {
    p_delete(PUI_PERSIST_SCHEMA_BASE + i);
  }
}

const pui_cache_stats_t *pui_cache_stats(void) {
  return &s_stats;
}

/* ---- Icon Cache ---- */
static uint8_t icon_ram_insert(uint32_t hash, const uint8_t bits[PUI_ICON_BYTES]) {
  int free_idx = -1;
  int oldest_idx = 0;
  uint32_t oldest_lru = 0xFFFFFFFFu;
  for (uint8_t i = 0; i < PUI_ICON_RAM_SLOTS; i++) {
    if (s_icon_ram[i].used && s_icon_ram[i].hash == hash) {
      memcpy(s_icon_ram[i].bits, bits, PUI_ICON_BYTES);
      s_icon_ram[i].lru = ++s_lru_clock;
      return i;
    }
    if (!s_icon_ram[i].used && free_idx < 0) free_idx = (int)i;
    if (s_icon_ram[i].used && s_icon_ram[i].lru < oldest_lru) {
      oldest_lru = s_icon_ram[i].lru;
      oldest_idx = (int)i;
    }
  }
  uint8_t slot = (free_idx >= 0) ? (uint8_t)free_idx : (uint8_t)oldest_idx;
  if (free_idx < 0) s_stats.icon_evictions++;
  s_icon_ram[slot].used = true;
  s_icon_ram[slot].hash = hash;
  s_icon_ram[slot].lru = ++s_lru_clock;
  memcpy(s_icon_ram[slot].bits, bits, PUI_ICON_BYTES);
  return slot;
}

const uint8_t *pui_cache_icon_get(uint32_t hash) {
  if (hash == 0) return NULL;
  /* Tier 1: RAM LRU */
  for (uint8_t i = 0; i < PUI_ICON_RAM_SLOTS; i++) {
    if (s_icon_ram[i].used && s_icon_ram[i].hash == hash) {
      s_icon_ram[i].lru = ++s_lru_clock;
      s_stats.icon_ram_hits++;
      return s_icon_ram[i].bits;
    }
  }
  /* Tier 2: Flash persist slot (direct-mapped by hash % 16) */
  uint32_t key = PUI_PERSIST_ICON_BASE + (hash % PUI_PERSIST_ICON_SLOTS);
  if (p_exists(key)) {
    if (p_read(key, &s_icon_flash_tmp, sizeof(s_icon_flash_tmp)) == (int)sizeof(s_icon_flash_tmp) &&
        s_icon_flash_tmp.hash == hash) {
      uint8_t slot = icon_ram_insert(hash, s_icon_flash_tmp.bits);
      s_stats.icon_flash_hits++;
      return s_icon_ram[slot].bits;
    }
  }
  s_stats.icon_misses++;
  return NULL;
}

void pui_cache_icon_put(uint32_t hash, const uint8_t bits[PUI_ICON_BYTES]) {
  if (hash == 0 || !bits) return;
  icon_ram_insert(hash, bits);
  s_icon_flash_tmp.hash = hash;
  memcpy(s_icon_flash_tmp.bits, bits, PUI_ICON_BYTES);
  uint32_t key = PUI_PERSIST_ICON_BASE + (hash % PUI_PERSIST_ICON_SLOTS);
  p_write(key, &s_icon_flash_tmp, sizeof(s_icon_flash_tmp));
}

uint8_t pui_cache_icon_ram_used(void) {
  uint8_t n = 0;
  for (uint8_t i = 0; i < PUI_ICON_RAM_SLOTS; i++) {
    if (s_icon_ram[i].used) n++;
  }
  return n;
}

void pui_cache_icon_mark_missing(uint32_t hash) {
  if (hash == 0) return;
  for (uint8_t i = 0; i < s_missing_count; i++) {
    if (s_missing_icons[i] == hash) return;
  }
  if (s_missing_count < PUI_MAX_PENDING_ICONS) {
    s_missing_icons[s_missing_count++] = hash;
  }
}

uint8_t pui_cache_icon_take_missing(uint32_t *out_hashes, uint8_t max_count) {
  if (!out_hashes || max_count == 0) return 0;
  uint8_t n = s_missing_count < max_count ? s_missing_count : max_count;
  for (uint8_t i = 0; i < n; i++) {
    out_hashes[i] = s_missing_icons[i];
  }
  if (n < s_missing_count) {
    memmove(s_missing_icons, s_missing_icons + n,
            (size_t)(s_missing_count - n) * sizeof(uint32_t));
  }
  s_missing_count = (uint8_t)(s_missing_count - n);
  return n;
}

/* ---- Schema Cache ---- */
static uint8_t schema_ram_insert(uint32_t path_hash, uint32_t schema_hash,
                                 const char *json, uint16_t len) {
  int free_idx = -1;
  int oldest_idx = 0;
  uint32_t oldest_lru = 0xFFFFFFFFu;
  for (uint8_t i = 0; i < PUI_SCHEMA_RAM_SLOTS; i++) {
    if (s_schema_ram[i].used && s_schema_ram[i].path_hash == path_hash) {
      s_schema_ram[i].schema_hash = schema_hash;
      s_schema_ram[i].len = len;
      memcpy(s_schema_ram[i].json, json, len);
      s_schema_ram[i].json[len] = '\0';
      s_schema_ram[i].lru = ++s_lru_clock;
      return i;
    }
    if (!s_schema_ram[i].used && free_idx < 0) free_idx = (int)i;
    if (s_schema_ram[i].used && s_schema_ram[i].lru < oldest_lru) {
      oldest_lru = s_schema_ram[i].lru;
      oldest_idx = (int)i;
    }
  }
  uint8_t slot = (free_idx >= 0) ? (uint8_t)free_idx : (uint8_t)oldest_idx;
  if (free_idx < 0) s_stats.schema_evictions++;
  s_schema_ram[slot].used = true;
  s_schema_ram[slot].path_hash = path_hash;
  s_schema_ram[slot].schema_hash = schema_hash;
  s_schema_ram[slot].len = len;
  s_schema_ram[slot].lru = ++s_lru_clock;
  memcpy(s_schema_ram[slot].json, json, len);
  s_schema_ram[slot].json[len] = '\0';
  return slot;
}

bool pui_cache_schema_get(const char *path, uint32_t *out_hash, char *out_json, size_t cap) {
  if (!path || !path[0]) return false;
  uint32_t ph = pui_fnv1a_str(path);

  /* Tier 1: RAM LRU */
  for (uint8_t i = 0; i < PUI_SCHEMA_RAM_SLOTS; i++) {
    if (s_schema_ram[i].used && s_schema_ram[i].path_hash == ph) {
      s_schema_ram[i].lru = ++s_lru_clock;
      s_stats.schema_ram_hits++;
      if (out_hash) *out_hash = s_schema_ram[i].schema_hash;
      if (out_json && cap > 0) {
        size_t n = s_schema_ram[i].len < cap - 1 ? s_schema_ram[i].len : cap - 1;
        memcpy(out_json, s_schema_ram[i].json, n);
        out_json[n] = '\0';
      }
      return true;
    }
  }

  /* Tier 2: Flash persist slot */
  uint32_t key = PUI_PERSIST_SCHEMA_BASE + (ph % PUI_PERSIST_SCHEMA_SLOTS);
  if (p_exists(key)) {
    int got = p_read(key, &s_schema_flash_tmp, sizeof(s_schema_flash_tmp));
    if (got >= (int)(sizeof(uint32_t) * 2 + sizeof(uint16_t)) &&
        s_schema_flash_tmp.path_hash == ph && s_schema_flash_tmp.len <= PUI_SCHEMA_FLASH_BYTES) {
      schema_ram_insert(ph, s_schema_flash_tmp.schema_hash, s_schema_flash_tmp.json, s_schema_flash_tmp.len);
      s_stats.schema_flash_hits++;
      if (out_hash) *out_hash = s_schema_flash_tmp.schema_hash;
      if (out_json && cap > 0) {
        size_t n = s_schema_flash_tmp.len < cap - 1 ? s_schema_flash_tmp.len : cap - 1;
        memcpy(out_json, s_schema_flash_tmp.json, n);
        out_json[n] = '\0';
      }
      return true;
    }
  }

  s_stats.schema_misses++;
  return false;
}

uint32_t pui_cache_schema_hash(const char *path) {
  uint32_t h = 0;
  if (pui_cache_schema_get(path, &h, NULL, 0)) return h;
  return 0;
}

void pui_cache_schema_put(const char *path, uint32_t hash, const char *json, size_t len) {
  if (!path || !path[0] || !json || len == 0 || len > PUI_SCHEMA_MAX_BYTES) return;
  uint32_t ph = pui_fnv1a_str(path);
  schema_ram_insert(ph, hash, json, (uint16_t)len);

  /* Persist compact schemas (<= 240 B) to Pebble flash; larger ones stay in RAM LRU */
  if (len <= PUI_SCHEMA_FLASH_BYTES) {
    memset(&s_schema_flash_tmp, 0, sizeof(s_schema_flash_tmp));
    s_schema_flash_tmp.path_hash = ph;
    s_schema_flash_tmp.schema_hash = hash;
    s_schema_flash_tmp.len = (uint16_t)len;
    memcpy(s_schema_flash_tmp.json, json, len);
    uint32_t key = PUI_PERSIST_SCHEMA_BASE + (ph % PUI_PERSIST_SCHEMA_SLOTS);
    p_write(key, &s_schema_flash_tmp, sizeof(uint32_t) * 2 + sizeof(uint16_t) + len);
  }
}

uint8_t pui_cache_schema_ram_used(void) {
  uint8_t n = 0;
  for (uint8_t i = 0; i < PUI_SCHEMA_RAM_SLOTS; i++) {
    if (s_schema_ram[i].used) n++;
  }
  return n;
}

/* ---- Home Deck Pins ---- */
static void save_pins(void) {
  s_pins.version = 1;
  p_write(PUI_PERSIST_HOME_DECK, &s_pins, sizeof(s_pins));
}

const pui_home_pins_t *pui_cache_pins_get(void) {
  return &s_pins;
}

bool pui_cache_pins_add(const char *widget_id) {
  if (!widget_id || !widget_id[0] || s_pins.count >= PUI_MAX_HOME_WIDGETS) return false;
  for (uint8_t i = 0; i < s_pins.count; i++) {
    if (strcmp(s_pins.ids[i], widget_id) == 0) return false;
  }
  strncpy(s_pins.ids[s_pins.count], widget_id, sizeof(s_pins.ids[0]) - 1);
  s_pins.ids[s_pins.count][sizeof(s_pins.ids[0]) - 1] = '\0';
  s_pins.count++;
  save_pins();
  return true;
}

bool pui_cache_pins_remove(uint8_t idx) {
  if (idx >= s_pins.count) return false;
  for (uint8_t i = idx; i + 1 < s_pins.count; i++) {
    memcpy(s_pins.ids[i], s_pins.ids[i + 1], sizeof(s_pins.ids[0]));
  }
  s_pins.count--;
  memset(s_pins.ids[s_pins.count], 0, sizeof(s_pins.ids[0]));
  save_pins();
  return true;
}

bool pui_cache_pins_move(uint8_t idx, int8_t delta) {
  if (idx >= s_pins.count) return false;
  int dst = (int)idx + (int)delta;
  if (dst < 0 || dst >= (int)s_pins.count) return false;
  char tmp[20];
  memcpy(tmp, s_pins.ids[idx], sizeof(tmp));
  memcpy(s_pins.ids[idx], s_pins.ids[dst], sizeof(tmp));
  memcpy(s_pins.ids[dst], tmp, sizeof(tmp));
  save_pins();
  return true;
}

void pui_cache_pins_sync_from_home(const pui_home_t *home) {
  if (!home || home->count == 0) return;
  if (s_pins.count > 0) return; /* keep user's custom deck order */
  s_pins.count = home->count <= PUI_MAX_HOME_WIDGETS ? home->count : PUI_MAX_HOME_WIDGETS;
  for (uint8_t i = 0; i < s_pins.count; i++) {
    strncpy(s_pins.ids[i], home->widgets[i].id, sizeof(s_pins.ids[0]) - 1);
    s_pins.ids[i][sizeof(s_pins.ids[0]) - 1] = '\0';
  }
  save_pins();
}

/* ---- Settings ---- */
const pui_settings_t *pui_cache_settings_get(void) { return &s_settings; }
pui_settings_t       *pui_cache_settings_mut(void) { return &s_settings; }
void pui_cache_settings_save(void) {
  s_settings.version = 1;
  p_write(PUI_PERSIST_SETTINGS, &s_settings, sizeof(s_settings));
}
