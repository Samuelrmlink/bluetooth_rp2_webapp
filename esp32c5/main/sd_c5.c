/*
 * Optional SPI MicroSD card driver (FatFs VFS at /sd) for ESP32-C5 / ESP32-C6.
 * Compiled only when CONFIG_BTGW_SD_SPI=y.
 */
#include "sd_c5.h"

#include "sdkconfig.h"
#if CONFIG_BTGW_SD_SPI

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sd_c5";

static sdmmc_card_t *s_card;
static bool          s_mounted;
static bool          s_bus_owned;
static char          s_state[16] = "none";
static char          s_error[64];

static bool seg_valid(const char *rel) {
    if (!rel) { return false; }
    if (strstr(rel, "..") || strchr(rel, '\\') || strchr(rel, ':')) {
        return false;
    }
    return true;
}

bool sd_c5_vfs_path(const char *rel, char *out, size_t cap) {
    if (!out || cap < sizeof(SD_C5_MOUNT_POINT) + 1u) { return false; }
    if (!rel) { rel = ""; }
    while (*rel == '/') { rel++; }
    if (!seg_valid(rel)) { return false; }
    int n = rel[0]
        ? snprintf(out, cap, "%s/%s", SD_C5_MOUNT_POINT, rel)
        : snprintf(out, cap, "%s", SD_C5_MOUNT_POINT);
    return n > 0 && (size_t)n < cap;
}

bool sd_c5_init(void) {
    if (s_mounted) { return true; }

#if CONFIG_BTGW_SD_CD_PIN >= 0
    gpio_config_t cd = {
        .pin_bit_mask = 1ULL << CONFIG_BTGW_SD_CD_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cd);
    if (gpio_get_level((gpio_num_t)CONFIG_BTGW_SD_CD_PIN) != 0) {
        snprintf(s_state, sizeof s_state, "none");
        s_error[0] = '\0';
        ESP_LOGI(TAG, "no card detected on CD GPIO %d", CONFIG_BTGW_SD_CD_PIN);
        return false;
    }
#endif

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = CONFIG_BTGW_SD_MOSI,
        .miso_io_num = CONFIG_BTGW_SD_MISO,
        .sclk_io_num = CONFIG_BTGW_SD_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = 4096,
    };

    esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err == ESP_OK) {
        s_bus_owned = true;
    } else if (err != ESP_ERR_INVALID_STATE) {
        snprintf(s_state, sizeof s_state, "error");
        snprintf(s_error, sizeof s_error, "spi_bus_initialize: %s", esp_err_to_name(err));
        ESP_LOGW(TAG, "%s", s_error);
        return false;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = CONFIG_BTGW_SD_FREQ_KHZ;

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = CONFIG_BTGW_SD_CS;
#if CONFIG_BTGW_SD_CD_PIN >= 0
    slot.gpio_cd = CONFIG_BTGW_SD_CD_PIN;
#else
    slot.gpio_cd = SDSPI_SLOT_NO_CD;
#endif
    slot.host_id = host.slot;

    esp_vfs_fat_sdmmc_mount_config_t mcfg = {
        .format_if_mount_failed = false,
        .max_files = 6,
        .allocation_unit_size = 16 * 1024,
    };

    err = esp_vfs_fat_sdspi_mount(SD_C5_MOUNT_POINT, &host, &slot, &mcfg, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        s_mounted = false;
        if (s_bus_owned) {
            spi_bus_free(SPI2_HOST);
            s_bus_owned = false;
        }
        snprintf(s_state, sizeof s_state, (err == ESP_ERR_TIMEOUT || err == ESP_ERR_INVALID_RESPONSE) ? "none" : "error");
        snprintf(s_error, sizeof s_error, "%s", esp_err_to_name(err));
        ESP_LOGW(TAG, "microSD mount failed (%s)", s_error);
        return false;
    }

    s_mounted = true;
    snprintf(s_state, sizeof s_state, "ok");
    s_error[0] = '\0';
    uint64_t bytes = (uint64_t)s_card->csd.capacity * (uint64_t)s_card->csd.sector_size;
    ESP_LOGI(TAG, "mounted %s (%llu MB, SCK=%d MOSI=%d MISO=%d CS=%d)",
             SD_C5_MOUNT_POINT, (unsigned long long)(bytes / (1024ULL * 1024ULL)),
             CONFIG_BTGW_SD_SCK, CONFIG_BTGW_SD_MOSI, CONFIG_BTGW_SD_MISO, CONFIG_BTGW_SD_CS);
    return true;
}

void sd_c5_unmount(void) {
    if (s_mounted && s_card) {
        esp_vfs_fat_sdcard_unmount(SD_C5_MOUNT_POINT, s_card);
    }
    s_card = NULL;
    s_mounted = false;
    if (s_bus_owned) {
        spi_bus_free(SPI2_HOST);
        s_bus_owned = false;
    }
    snprintf(s_state, sizeof s_state, "none");
}

bool sd_c5_remount(void) {
    sd_c5_unmount();
    return sd_c5_init();
}

bool sd_c5_mounted(void) {
    return s_mounted;
}

const char *sd_c5_state(void) {
    return s_state;
}

bool sd_c5_usage(uint64_t *used_bytes, uint64_t *total_bytes) {
    if (!s_mounted) { return false; }
    uint64_t tot = 0, fre = 0;
    if (esp_vfs_fat_info(SD_C5_MOUNT_POINT, &tot, &fre) != ESP_OK) {
        return false;
    }
    if (total_bytes) { *total_bytes = tot; }
    if (used_bytes) { *used_bytes = (tot >= fre) ? (tot - fre) : 0ULL; }
    return true;
}

static const char *fat_type_str(BYTE fs_type) {
    switch (fs_type) {
        case FS_FAT12: return "FAT12";
        case FS_FAT16: return "FAT16";
        case FS_FAT32: return "FAT32";
        case FS_EXFAT: return "exFAT";
        default:       return "";
    }
}

int sd_c5_status_json(char *dst, size_t cap) {
    if (!dst || cap < 64u) { return -1; }
    if (!s_mounted || !s_card) {
        return snprintf(dst, cap,
                        "{\"state\":\"%s\",\"present\":false,\"fs\":\"\",\"free_bytes\":0,\"total_bytes\":0,"
                        "\"used_bytes\":0,\"error\":\"%s\",\"card\":null,\"geom\":null,"
                        "\"pins\":{\"sck\":%d,\"mosi\":%d,\"miso\":%d,\"cs\":%d,\"cd\":%d,\"freq_khz\":%d}}",
                        s_state, s_error,
                        CONFIG_BTGW_SD_SCK, CONFIG_BTGW_SD_MOSI, CONFIG_BTGW_SD_MISO,
                        CONFIG_BTGW_SD_CS, CONFIG_BTGW_SD_CD_PIN, CONFIG_BTGW_SD_FREQ_KHZ);
    }

    uint64_t total_b = 0, used_b = 0;
    sd_c5_usage(&used_b, &total_b);
    uint64_t free_b = total_b >= used_b ? (total_b - used_b) : 0ULL;

    FATFS *fs = NULL;
    DWORD fre_clust = 0;
    const char *fs_name = "";
    uint32_t sec_bytes = s_card->csd.sector_size ? (uint32_t)s_card->csd.sector_size : 512u;
    uint32_t spc = 0, clus_bytes = 0, clusters = 0, fat_secs = 0, n_fats = 0;
    bool have_geom = false;
    if (f_getfree("0:", &fre_clust, &fs) == FR_OK && fs) {
        fs_name = fat_type_str(fs->fs_type);
        spc = (uint32_t)fs->csize;
        clus_bytes = spc * sec_bytes;
        clusters = (fs->n_fatent >= 2u) ? (uint32_t)(fs->n_fatent - 2u) : 0u;
        fat_secs = (uint32_t)fs->fsize;
        n_fats = (uint32_t)fs->n_fats;
        have_geom = true;
    }

    uint64_t card_bytes = (uint64_t)s_card->csd.capacity * (uint64_t)sec_bytes;
    const char *ctype = (card_bytes > (32ULL * 1024ULL * 1024ULL * 1024ULL)) ? "SDXC"
                      : (card_bytes > (2ULL * 1024ULL * 1024ULL * 1024ULL)) ? "SDHC" : "SDSC";
    unsigned rev_maj = (unsigned)((s_card->cid.revision >> 4) & 0xFu);
    unsigned rev_min = (unsigned)(s_card->cid.revision & 0xFu);
    unsigned yr = 2000u + (unsigned)((s_card->cid.date >> 4) & 0xFFu);
    unsigned mo = (unsigned)(s_card->cid.date & 0xFu);
    char oem[3];
    oem[0] = (char)((s_card->cid.oem_id >> 8) & 0xFFu);
    oem[1] = (char)(s_card->cid.oem_id & 0xFFu);
    oem[2] = '\0';
    for (int i = 0; i < 2; i++) {
        if ((unsigned char)oem[i] < 0x20u || (unsigned char)oem[i] >= 0x7Fu) { oem[i] = ' '; }
    }
    char cname[6];
    memcpy(cname, s_card->cid.name, 5);
    cname[5] = '\0';
    for (int i = 0; i < 5; i++) {
        if ((unsigned char)cname[i] < 0x20u || (unsigned char)cname[i] >= 0x7Fu) { cname[i] = ' '; }
    }

    int n = snprintf(dst, cap,
                     "{\"state\":\"ok\",\"present\":true,\"fs\":\"%s\","
                     "\"free_bytes\":%llu,\"total_bytes\":%llu,\"used_bytes\":%llu,",
                     fs_name, (unsigned long long)free_b, (unsigned long long)total_b,
                     (unsigned long long)used_b);
    if (n < 0 || (size_t)n >= cap) { return -1; }

    int m = 0;
    if (have_geom) {
        m = snprintf(dst + n, cap - (size_t)n,
                     "\"geom\":{\"sector_bytes\":%lu,\"sectors_per_cluster\":%lu,"
                     "\"cluster_bytes\":%lu,\"clusters\":%lu,\"fat_sectors\":%lu,\"n_fats\":%lu},",
                     (unsigned long)sec_bytes, (unsigned long)spc, (unsigned long)clus_bytes,
                     (unsigned long)clusters, (unsigned long)fat_secs, (unsigned long)n_fats);
    } else {
        m = snprintf(dst + n, cap - (size_t)n, "\"geom\":null,");
    }
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    n += m;

    m = snprintf(dst + n, cap - (size_t)n,
                 "\"card\":{\"bytes\":%llu,\"type\":\"%s\",\"cid\":{\"mid\":%u,\"oem\":\"%s\","
                 "\"name\":\"%s\",\"rev\":\"%u.%u\",\"serial\":\"0x%08lx\",\"date\":\"%04u-%02u\"}},"
                 "\"pins\":{\"sck\":%d,\"mosi\":%d,\"miso\":%d,\"cs\":%d,\"cd\":%d,\"freq_khz\":%d}}",
                 (unsigned long long)card_bytes, ctype, (unsigned)s_card->cid.mfg_id, oem, cname,
                 rev_maj, rev_min, (unsigned long)s_card->cid.serial, yr, mo,
                 CONFIG_BTGW_SD_SCK, CONFIG_BTGW_SD_MOSI, CONFIG_BTGW_SD_MISO,
                 CONFIG_BTGW_SD_CS, CONFIG_BTGW_SD_CD_PIN, CONFIG_BTGW_SD_FREQ_KHZ);
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    return n + m;
}

#endif /* CONFIG_BTGW_SD_SPI */
