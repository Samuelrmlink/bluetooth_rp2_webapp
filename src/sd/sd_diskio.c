/* FatFs's disk_* on sd_card.c: one drive, 512-byte sectors. */
#include "ff.h"
#include "diskio.h"
#include "sd/sd_card.h"
#include "sd/sd_port.h"

/* FF_YIELD (ffconf.h): FatFs's long CPU-only loops yield here. */
void ff_yield(void) {
    sd_port_maybe_yield(SD_SLICE_US);
}

/* FatFs timestamp (FF_FS_NORTC = 0): UTC from SNTP via sd_port_unix_time(),
 * falling back to 2026-01-01 00:00:00 UTC before SNTP has synced. */
DWORD get_fattime(void) {
    int64_t ts = sd_port_unix_time();
    if (ts <= 0) {
        return ((DWORD)(2026 - 1980) << 25) | (1u << 21) | (1u << 16);
    }
    int64_t days = ts / 86400;
    int64_t rem  = ts % 86400;
    if (rem < 0) { rem += 86400; days -= 1; }
    int hour = (int)(rem / 3600);
    int min  = (int)((rem % 3600) / 60);
    int sec  = (int)(rem % 60);
    /* Howard Hinnant's civil_from_days (days since 1970-01-01). */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int year = (int)(yoe) + (int)(era * 400);
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    int day = (int)(doy - (153u * mp + 2u) / 5u + 1u);
    int mon = (int)(mp + (mp < 10u ? 3u : -9u));
    if (mon <= 2) { year++; }
    if (year < 1980) {
        return ((DWORD)(2026 - 1980) << 25) | (1u << 21) | (1u << 16);
    }
    if (year > 2107) { year = 2107; }
    return ((DWORD)(year - 1980) << 25)
         | ((DWORD)mon << 21)
         | ((DWORD)day << 16)
         | ((DWORD)hour << 11)
         | ((DWORD)min << 5)
         | ((DWORD)(sec / 2));
}

DSTATUS disk_initialize(BYTE pdrv) {
    if (pdrv != 0) { return STA_NOINIT; }
    if (!sd_card_present()) { return STA_NOINIT | STA_NODISK; }
    if (!sd_card_ready() && sd_card_init() != SD_OK) { return STA_NOINIT; }
    return 0;
}

DSTATUS disk_status(BYTE pdrv) {
    if (pdrv != 0) { return STA_NOINIT; }
    if (!sd_card_present()) {
        sd_card_forget();
        return STA_NOINIT | STA_NODISK;
    }
    return sd_card_ready() ? 0 : STA_NOINIT;
}

static DRESULT res(int e) {
    switch (e) {
    case SD_OK:      return RES_OK;
    case SD_ENOCARD: return RES_NOTRDY;
    case SD_EPARAM:  return RES_PARERR;
    default:         return RES_ERROR;
    }
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || count == 0) { return RES_PARERR; }
    return res(sd_card_read((uint64_t)sector, buff, count));
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || count == 0) { return RES_PARERR; }
    return res(sd_card_write((uint64_t)sector, buff, count));
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (pdrv != 0) { return RES_PARERR; }
    if (!sd_card_ready()) { return RES_NOTRDY; }
    switch (cmd) {
    case CTRL_SYNC:        return res(sd_card_sync());
    case GET_SECTOR_COUNT: *(LBA_t *)buff = (LBA_t)sd_card_info()->sectors; return RES_OK;
    case GET_SECTOR_SIZE:  *(WORD *)buff = 512; return RES_OK;
    case GET_BLOCK_SIZE:   *(DWORD *)buff = 1; return RES_OK;
    default:               return RES_PARERR;
    }
}
