/* RP2040 implementation of ota/ota_slot.h, plus the trailer and boot-state
 * helpers the image manager needs. The RP2350 file ota_slot.c is not linked
 * into this image. */
#ifndef OTA_RP2040_SLOT_H
#define OTA_RP2040_SLOT_H

#include "ota/ota_slot.h"
#include "ota/rp2040_map.h"

/* Kept by a reference in ota_slot_init. --gc-sections would drop it otherwise.
 * The bootloader does not have this symbol; the packer reads it from the bin. */
extern const rp2040_ver_mark_t btgw_rp2040_ver;

bool rp2040_slot_read_trailer(int which, rp2040_trailer_t *out);
int rp2040_slot_write_trailer(int which, const rp2040_trailer_t *t);
int rp2040_slot_erase_trailer(int which);
/* Trailer crc, image_len, stack pointer, and a thumb reset in this slot.
 * The bootloader also checks SHA-256. The running image does not, because
 * that hash already ran when the trailer was written. */
bool rp2040_slot_trailer_bootable(int which);
/* True when the boot record names this slot and it still has tries left. */
bool rp2040_slot_is_pending(int which);
/* Write pending=slot, tries=1. 0, or -1 if that slot has no bootable trailer. */
int rp2040_arm_trial(int slot);
/* active=running slot, pending cleared. */
int rp2040_confirm_running(void);

#endif
