#ifndef OTA_RP2040_LOGIC_H
#define OTA_RP2040_LOGIC_H

#include "ota/rp2040_map.h"

/* Pure helpers. The CRC is src/ota/crc32.c, the same one LittleFS hashing uses.
 * Flash programming stays in the bootloader and in rp2040_slot.c. */

bool rp2040_state_ok(const rp2040_boot_state_t *s);
void rp2040_state_seal(rp2040_boot_state_t *s);
const rp2040_boot_state_t *rp2040_state_choose(const rp2040_boot_state_t *a,
                                              const rp2040_boot_state_t *b);
/* 0 or 1: the state sector to overwrite (the older copy). */
int rp2040_state_dest(const rp2040_boot_state_t *a, const rp2040_boot_state_t *b);

bool rp2040_trailer_ok(const rp2040_trailer_t *t);
void rp2040_trailer_seal(rp2040_trailer_t *t);
bool rp2040_find_ver(const uint8_t *image, uint32_t len, uint16_t *major, uint16_t *minor);

#endif
