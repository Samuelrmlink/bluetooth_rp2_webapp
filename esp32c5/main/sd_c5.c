/*
 * Optional SPI MicroSD card driver (FatFs VFS at /sd) for ESP32-C5 / ESP32-C6.
 * Compiled only when CONFIG_BTGW_SD_SPI=y.
 * Uses shared src/sd/sd_status_json.c for canonical Settings UI JSON & format math.
 */
#include "sd_c5.h"

#include "sdkconfig.h"
#if CONFIG_BTGW_SD_SPI

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "api/json_escape.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_api.h"
#include "sd/sd_status_json.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sd_c5";

static sdmmc_card_t *s_card;
static bool          s_mounted;
static bool          s_bus_owned;
static char          s_state[16] = "none";
static char          s_error[64];

static struct {
    int        state;
    char       phase[24];
    uint32_t   done;
    uint32_t   total;
    int        fs;
    uint32_t   cluster;
    char       error[64];
    pipe_ref_t origin;
    long       rid;
} s_fmt;

static struct {
    int        state;
    uint32_t   mb;
    uint32_t   chunk;
    uint32_t   done_kb;
    uint32_t   write_kbps;
    uint32_t   read_kbps;
    uint32_t   busy_max_us;
    char       error[48];
    pipe_ref_t origin;
    long       rid;
} s_bench;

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

static const char *fat_type_str(BYTE fs_type) {
    switch (fs_type) {
        case FS_FAT12: return "fat12";
        case FS_FAT16: return "fat16";
        case FS_FAT32: return "fat32";
        case FS_EXFAT: return "exfat";
        default:       return "-";
    }
}

static void emit_sd_state(void) {
    uint64_t used_b = 0, total_b = 0;
    const char *fs_name = "-";
    if (s_mounted && s_card) {
        sd_c5_usage(&used_b, &total_b);
        FATFS *fs = NULL;
        DWORD fre_clust = 0;
        if (f_getfree("0:", &fre_clust, &fs) == FR_OK && fs) {
            fs_name = fat_type_str(fs->fs_type);
        }
    }
    uint64_t free_b = total_b >= used_b ? (total_b - used_b) : 0ULL;
    sd_status_info_t st = {
        .present = s_mounted || strcmp(s_state, "none") != 0,
        .mounted = s_mounted,
        .state = s_state,
        .fs = fs_name,
        .total_bytes = total_b,
        .free_bytes = free_b,
    };
    char ev[192];
    if (sd_state_fmt_json(ev, sizeof ev, &st) > 0) {
        http_api_emit("sd.state", ev);
    }
}

static void emit_fmt_progress(void) {
    char err_esc[96], ev[224];
    api_json_escape(err_esc, sizeof err_esc, s_fmt.error);
    snprintf(ev, sizeof ev,
             "{\"kind\":\"format\",\"state\":\"%s\",\"phase\":\"%s\","
             "\"done\":%lu,\"total\":%lu,\"error\":\"%s\"}",
             sd_fmt_state_name(s_fmt.state), s_fmt.phase,
             (unsigned long)s_fmt.done, (unsigned long)s_fmt.total, err_esc);
    if (pipe_ref_valid(s_fmt.origin)) {
        (void)http_api_emit_to(s_fmt.origin, s_fmt.rid, "sd.progress", ev);
    } else {
        http_api_emit("sd.progress", ev);
    }
}

static void emit_bench_progress(void) {
    char err_esc[80], ev[224];
    api_json_escape(err_esc, sizeof err_esc, s_bench.error);
    snprintf(ev, sizeof ev,
             "{\"kind\":\"bench\",\"state\":\"%s\",\"mb\":%lu,\"done_kb\":%lu,"
             "\"write_kBps\":%lu,\"read_kBps\":%lu,\"error\":\"%s\"}",
             sd_fmt_state_name(s_bench.state), (unsigned long)s_bench.mb,
             (unsigned long)s_bench.done_kb, (unsigned long)s_bench.write_kbps,
             (unsigned long)s_bench.read_kbps, err_esc);
    if (pipe_ref_valid(s_bench.origin)) {
        (void)http_api_emit_to(s_bench.origin, s_bench.rid, "sd.progress", ev);
    } else {
        http_api_emit("sd.progress", ev);
    }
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
    bool ok = sd_c5_init();
    emit_sd_state();
    return ok;
}

bool sd_c5_mounted(void) {
    return s_mounted;
}

const char *sd_c5_state(void) {
    return (s_fmt.state == SD_OP_STATE_RUNNING) ? "formatting" : s_state;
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

static void sd_format_task(void *arg) {
    (void)arg;
    snprintf(s_state, sizeof s_state, "formatting");
    snprintf(s_fmt.phase, sizeof s_fmt.phase, "writing");
    emit_sd_state();
    emit_fmt_progress();

    void *work = malloc(4096);
    if (!work) {
        s_fmt.state = SD_OP_STATE_ERROR;
        snprintf(s_fmt.phase, sizeof s_fmt.phase, "failed");
        snprintf(s_fmt.error, sizeof s_fmt.error, "out of memory");
        snprintf(s_state, sizeof s_state, s_mounted ? "ok" : "error");
        emit_fmt_progress();
        emit_sd_state();
        vTaskDelete(NULL);
        return;
    }

    uint64_t card_bytes = s_card
        ? (uint64_t)s_card->csd.capacity * (uint64_t)(s_card->csd.sector_size ? s_card->csd.sector_size : 512u)
        : 0ULL;
    MKFS_PARM opt = {
        .fmt = FM_FAT32,
        .n_fat = 0,
        .align = sd_fmt_default_align(card_bytes),
        .n_root = 0,
        .au_size = s_fmt.cluster,
    };
#ifdef FM_EXFAT
    if (s_fmt.fs == SD_FMT_EXFAT) {
        opt.fmt = FM_EXFAT;
    }
#endif

    FRESULT fr = f_mkfs("0:", &opt, work, 4096);
    free(work);

    if (fr != FR_OK) {
        s_fmt.state = SD_OP_STATE_ERROR;
        snprintf(s_fmt.phase, sizeof s_fmt.phase, "failed");
        snprintf(s_fmt.error, sizeof s_fmt.error, "f_mkfs err %d", (int)fr);
        snprintf(s_state, sizeof s_state, s_mounted ? "ok" : "error");
        emit_fmt_progress();
        emit_sd_state();
        vTaskDelete(NULL);
        return;
    }

    snprintf(s_fmt.phase, sizeof s_fmt.phase, "mounting");
    emit_fmt_progress();
    if (!sd_c5_remount()) {
        s_fmt.state = SD_OP_STATE_ERROR;
        snprintf(s_fmt.phase, sizeof s_fmt.phase, "failed");
        snprintf(s_fmt.error, sizeof s_fmt.error, "formatted, but mount failed");
        emit_fmt_progress();
        vTaskDelete(NULL);
        return;
    }

    s_fmt.done = s_fmt.total;
    s_fmt.state = SD_OP_STATE_DONE;
    snprintf(s_fmt.phase, sizeof s_fmt.phase, "done");
    s_fmt.error[0] = '\0';
    emit_fmt_progress();
    vTaskDelete(NULL);
}

bool sd_c5_format_start(const char *fs, uint32_t cluster, char *err, size_t err_cap) {
    if (s_fmt.state == SD_OP_STATE_RUNNING) {
        if (err) { snprintf(err, err_cap, "format already running"); }
        return false;
    }
    if (!s_mounted || !s_card) {
        if (err) { snprintf(err, err_cap, "no card"); }
        return false;
    }
    int fid = (fs && strcmp(fs, "exfat") == 0) ? SD_FMT_EXFAT
            : (fs && strcmp(fs, "fat32") == 0) ? SD_FMT_FAT32 : SD_FMT_NONE;
    if (fid == SD_FMT_NONE) {
        if (err) { snprintf(err, err_cap, "fs: \"fat32\" or \"exfat\""); }
        return false;
    }
#ifndef FM_EXFAT
    if (fid == SD_FMT_EXFAT) {
        if (err) { snprintf(err, err_cap, "exFAT not enabled on this image"); }
        return false;
    }
#endif
    uint32_t sec_bytes = s_card->csd.sector_size ? (uint32_t)s_card->csd.sector_size : 512u;
    uint64_t card_bytes = (uint64_t)s_card->csd.capacity * (uint64_t)sec_bytes;
    if (!cluster) {
        cluster = sd_fmt_default_cluster(fid, card_bytes);
    }
    const char *why = NULL;
    if (!sd_fmt_cluster_ok(fid, cluster, card_bytes, &why)) {
        if (err) { snprintf(err, err_cap, "%s", why ? why : "invalid cluster"); }
        return false;
    }

    memset(&s_fmt, 0, sizeof s_fmt);
    s_fmt.state = SD_OP_STATE_RUNNING;
    snprintf(s_fmt.phase, sizeof s_fmt.phase, "starting");
    s_fmt.fs = fid;
    s_fmt.cluster = cluster;
    s_fmt.total = sd_fmt_est_sectors(fid, cluster, card_bytes);
    s_fmt.origin = http_api_current_pipe();
    s_fmt.rid = http_api_current_rpc_id();

    if (xTaskCreate(sd_format_task, "sd_fmt", 4096, NULL, 3, NULL) != pdPASS) {
        s_fmt.state = SD_OP_STATE_ERROR;
        snprintf(s_fmt.error, sizeof s_fmt.error, "task alloc failed");
        if (err) { snprintf(err, err_cap, "out of memory"); }
        return false;
    }
    return true;
}

static void sd_bench_task(void *arg) {
    (void)arg;
    const char *path = SD_C5_MOUNT_POINT "/BTGW-BENCH.bin";
    const size_t chunk = 4096u;
    uint8_t *buf = (uint8_t *)malloc(chunk);
    if (!buf) {
        s_bench.state = SD_OP_STATE_ERROR;
        snprintf(s_bench.error, sizeof s_bench.error, "out of memory");
        emit_bench_progress();
        vTaskDelete(NULL);
        return;
    }
    for (size_t i = 0; i < chunk; i++) {
        buf[i] = (uint8_t)(i * 31u + 7u);
    }
    uint64_t total = (uint64_t)s_bench.mb * 1000000ULL;
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(buf);
        s_bench.state = SD_OP_STATE_ERROR;
        snprintf(s_bench.error, sizeof s_bench.error, "open failed");
        emit_bench_progress();
        vTaskDelete(NULL);
        return;
    }
    emit_bench_progress();
    int64_t t0 = esp_timer_get_time();
    int64_t last_emit = t0;
    uint32_t max_us = 0;
    bool ok = true;
    for (uint64_t done = 0; done < total; done += chunk) {
        int64_t w0 = esp_timer_get_time();
        if (fwrite(buf, 1, chunk, f) != chunk) {
            ok = false;
            break;
        }
        int64_t w1 = esp_timer_get_time();
        if ((uint32_t)(w1 - w0) > max_us) { max_us = (uint32_t)(w1 - w0); }
        s_bench.done_kb = (uint32_t)((done + chunk) / 1000ULL);
        if (w1 - last_emit >= 500000LL) {
            last_emit = w1;
            emit_bench_progress();
        }
    }
    int cr = fclose(f);
    int64_t write_us = esp_timer_get_time() - t0;
    if (!ok || cr != 0) {
        unlink(path);
        free(buf);
        s_bench.state = SD_OP_STATE_ERROR;
        snprintf(s_bench.error, sizeof s_bench.error, "write failed");
        emit_bench_progress();
        vTaskDelete(NULL);
        return;
    }
    s_bench.write_kbps = write_us > 0 ? (uint32_t)(total * 1000ULL / (uint64_t)write_us) : 0u;
    s_bench.busy_max_us = max_us;

    f = fopen(path, "rb");
    if (!f) {
        unlink(path);
        free(buf);
        s_bench.state = SD_OP_STATE_ERROR;
        snprintf(s_bench.error, sizeof s_bench.error, "reopen failed");
        emit_bench_progress();
        vTaskDelete(NULL);
        return;
    }
    t0 = esp_timer_get_time();
    for (uint64_t done = 0; done < total; done += chunk) {
        if (fread(buf, 1, chunk, f) == 0) {
            break;
        }
    }
    int64_t read_us = esp_timer_get_time() - t0;
    fclose(f);
    unlink(path);
    free(buf);

    s_bench.read_kbps = read_us > 0 ? (uint32_t)(total * 1000ULL / (uint64_t)read_us) : 0u;
    s_bench.state = SD_OP_STATE_DONE;
    s_bench.error[0] = '\0';
    emit_bench_progress();
    vTaskDelete(NULL);
}

bool sd_c5_bench_start(uint32_t mb, char *err, size_t err_cap) {
    if (s_bench.state == SD_OP_STATE_RUNNING) {
        if (err) { snprintf(err, err_cap, "bench already running"); }
        return false;
    }
    if (!s_mounted || !s_card || s_fmt.state == SD_OP_STATE_RUNNING) {
        if (err) { snprintf(err, err_cap, "card not ready"); }
        return false;
    }
    if (mb == 0u || mb > 4096u) { mb = 10u; }
    memset(&s_bench, 0, sizeof s_bench);
    s_bench.state = SD_OP_STATE_RUNNING;
    s_bench.mb = mb;
    s_bench.chunk = 4096u;
    s_bench.origin = http_api_current_pipe();
    s_bench.rid = http_api_current_rpc_id();
    if (xTaskCreate(sd_bench_task, "sd_bench", 4096, NULL, 3, NULL) != pdPASS) {
        s_bench.state = SD_OP_STATE_ERROR;
        snprintf(s_bench.error, sizeof s_bench.error, "task alloc failed");
        if (err) { snprintf(err, err_cap, "out of memory"); }
        return false;
    }
    return true;
}

int sd_c5_status_json(char *dst, size_t cap) {
    if (!dst || cap < 64u) { return -1; }
    sd_status_info_t st;
    memset(&st, 0, sizeof st);

    st.state = sd_c5_state();
    st.mounted = s_mounted && s_card != NULL;
    st.present = st.mounted || strcmp(st.state, "none") != 0;
    st.fs = "-";
    st.error = (!st.mounted && s_error[0]) ? s_error : NULL;

    st.bus.type = "spi";
    st.bus.width = 1u;
    st.bus.clock_khz = (uint32_t)CONFIG_BTGW_SD_FREQ_KHZ;
    st.bus.crc = false;

    st.has_pins = true;
    st.pins.sck = CONFIG_BTGW_SD_SCK;
    st.pins.mosi = CONFIG_BTGW_SD_MOSI;
    st.pins.miso = CONFIG_BTGW_SD_MISO;
    st.pins.cs = CONFIG_BTGW_SD_CS;
    st.pins.cd = CONFIG_BTGW_SD_CD_PIN;
    st.pins.freq_khz = CONFIG_BTGW_SD_FREQ_KHZ;

    st.format.available = true;
    st.format.state = s_fmt.state;
    st.format.phase = s_fmt.phase;
    st.format.done = s_fmt.done;
    st.format.total = s_fmt.total;
    st.format.fs = s_fmt.fs;
    st.format.cluster = s_fmt.cluster;
    st.format.error = s_fmt.error;

    st.bench.state = s_bench.state;
    st.bench.mb = s_bench.mb;
    st.bench.chunk = s_bench.chunk;
    st.bench.done_kb = s_bench.done_kb;
    st.bench.write_kbps = s_bench.write_kbps;
    st.bench.read_kbps = s_bench.read_kbps;
    st.bench.busy_max_us = s_bench.busy_max_us;
    st.bench.error = s_bench.error;

    if (st.mounted && s_card) {
        uint64_t total_b = 0, used_b = 0;
        sd_c5_usage(&used_b, &total_b);
        st.total_bytes = total_b;
        st.free_bytes = total_b >= used_b ? (total_b - used_b) : 0ULL;

        FATFS *fs = NULL;
        DWORD fre_clust = 0;
        uint32_t sec_bytes = s_card->csd.sector_size ? (uint32_t)s_card->csd.sector_size : 512u;
        if (f_getfree("0:", &fre_clust, &fs) == FR_OK && fs) {
            st.fs = fat_type_str(fs->fs_type);
            st.has_geom = true;
            st.geom.sector_bytes = sec_bytes;
            st.geom.sectors_per_cluster = (uint32_t)fs->csize;
            st.geom.cluster_bytes = (uint32_t)fs->csize * sec_bytes;
            st.geom.clusters = (fs->n_fatent >= 2u) ? (uint32_t)(fs->n_fatent - 2u) : 0u;
            st.geom.fat_sectors = (uint32_t)fs->fsize;
            st.geom.n_fats = (uint8_t)fs->n_fats;
        }

        uint64_t card_bytes = (uint64_t)s_card->csd.capacity * (uint64_t)sec_bytes;
        st.has_card = true;
        st.card.bytes = card_bytes;
        st.card.sdhc = card_bytes > (2ULL * 1024ULL * 1024ULL * 1024ULL);
        st.card.cid_ok = true;
        st.card.mid = (uint8_t)s_card->cid.mfg_id;
        st.card.oem[0] = (char)((s_card->cid.oem_id >> 8) & 0xFFu);
        st.card.oem[1] = (char)(s_card->cid.oem_id & 0xFFu);
        st.card.oem[2] = '\0';
        memcpy(st.card.name, s_card->cid.name, 5);
        st.card.name[5] = '\0';
        st.card.rev_major = (uint8_t)((s_card->cid.revision >> 4) & 0xFu);
        st.card.rev_minor = (uint8_t)(s_card->cid.revision & 0xFu);
        st.card.serial = (uint32_t)s_card->cid.serial;
        st.card.year = (uint16_t)(2000u + (unsigned)((s_card->cid.date >> 4) & 0xFFu));
        st.card.month = (uint8_t)(s_card->cid.date & 0xFu);
    }

    return sd_status_fmt_json(dst, cap, &st);
}

#endif /* CONFIG_BTGW_SD_SPI */
