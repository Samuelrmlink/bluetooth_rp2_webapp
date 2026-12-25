/*
 * Shared SD card status JSON serializer & FAT32/exFAT format math.
 */
#include "sd/sd_status_json.h"

#include <stdio.h>
#include <string.h>

#include "api/json_escape.h"

#define SD_GIB (1024ull * 1024u * 1024u)

int sd_fmt_default_fs(uint64_t bytes) {
    /* SDXC (> 32 GiB) is exFAT by the SD spec; SDHC and smaller FAT32. */
    return bytes > 32u * SD_GIB ? SD_FMT_EXFAT : SD_FMT_FAT32;
}

uint32_t sd_fmt_default_cluster(int fs, uint64_t bytes) {
    if (fs == SD_FMT_EXFAT) {
        return bytes <= 32u * SD_GIB ? 32768u : bytes <= 256u * SD_GIB ? 131072u : 262144u;
    }
    if (bytes >= 4u * SD_GIB) {
        return 32768u;
    }
    uint32_t c = 32768u;
    while (c > 4096u && bytes / c < 70000u) {
        c /= 2u;
    }
    return c;
}

uint32_t sd_fmt_default_align(uint64_t bytes) {
    /* Erase-block alignment in 512 B sectors: 4 MiB up to 32 GiB, 16 MiB above. */
    return bytes <= 32u * SD_GIB ? 8192u : 32768u;
}

bool sd_fmt_cluster_ok(int fs, uint32_t cluster, uint64_t bytes, const char **err) {
    const char *why = NULL;
    uint32_t hi = (fs == SD_FMT_EXFAT) ? 1048576u : 65536u;
    if (cluster < 4096u || cluster > hi || (cluster & (cluster - 1u)) != 0u) {
        why = (fs == SD_FMT_EXFAT)
            ? "cluster: 4 KB to 1 MB, a power of two"
            : "cluster: 4 KB to 64 KB, a power of two";
        if (err) { *err = why; }
        return false;
    }
    uint64_t sectors = bytes / 512u;
    uint64_t align = sd_fmt_default_align(bytes);
    uint64_t data = sectors > align * 2u ? sectors - align : 0u;
    uint64_t clusters = data / (cluster / 512u);
    if (fs == SD_FMT_FAT32) {
        if (clusters < 65526u + 1024u) {
            if (err) { *err = "too few clusters for FAT32 on this card: choose a smaller cluster"; }
            return false;
        }
        if (clusters > 0x0FFFFFF5u) {
            if (err) { *err = "too many clusters for FAT32: choose a larger cluster"; }
            return false;
        }
    } else if (clusters < 16u || clusters > 0x7FFFFFFDu) {
        if (err) { *err = "cluster count out of range for exFAT"; }
        return false;
    }
    return true;
}

uint32_t sd_fmt_est_sectors(int fs, uint32_t cluster, uint64_t bytes) {
    if (cluster < 512u) { return 0u; }
    uint64_t spc = cluster / 512u;
    uint64_t clusters = bytes / 512u / spc;
    uint64_t fat = (clusters * 4u + 511u) / 512u;
    uint64_t t;
    if (fs == SD_FMT_FAT32) {
        t = 1u + 32u + 2u * fat + spc;
    } else {
        uint64_t bitmap = (clusters / 8u + 511u) / 512u;
        t = 1u + 24u + fat + bitmap + 12u + spc;
    }
    return t > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)t;
}

const char *sd_fmt_fs_name(int fs) {
    if (fs == SD_FMT_EXFAT) { return "exfat"; }
    if (fs == SD_FMT_FAT32) { return "fat32"; }
    return "";
}

const char *sd_fmt_state_name(int state) {
    static const char *const names[4] = { "idle", "running", "done", "error" };
    return names[state & 3];
}

static void clean_cid_str(char *dst, size_t cap, const char *src, size_t max_in) {
    size_t n = 0;
    for (size_t i = 0; i < max_in && src[i] && n + 1 < cap; i++) {
        unsigned char c = (unsigned char)src[i];
        dst[n++] = (c >= 0x20u && c < 0x7Fu) ? (char)c : ' ';
    }
    dst[n] = '\0';
}

int sd_format_part_fmt_json(char *dst, size_t cap, const sd_status_info_t *st) {
    if (!dst || cap == 0u || !st) { return -1; }
    char ferr[96];
    api_json_escape(ferr, sizeof ferr, st->format.error ? st->format.error : "");
    int n = snprintf(dst, cap,
                     "\"format\":{\"available\":%s,\"state\":\"%s\",\"phase\":\"%s\",\"done\":%lu,\"total\":%lu,"
                     "\"fs\":\"%s\",\"cluster\":%lu,\"error\":\"%s\"}",
                     st->format.available ? "true" : "false",
                     sd_fmt_state_name(st->format.state),
                     st->format.phase ? st->format.phase : "",
                     (unsigned long)st->format.done,
                     (unsigned long)st->format.total,
                     sd_fmt_fs_name(st->format.fs),
                     (unsigned long)st->format.cluster,
                     ferr);
    if (n < 0 || (size_t)n >= cap) { return -1; }

    int m;
    if (st->has_card) {
        const char *ctype = st->card.bytes > 32u * SD_GIB ? "SDXC" : st->card.sdhc ? "SDHC" : "SDSC";
        int dfs = sd_fmt_default_fs(st->card.bytes);
        m = snprintf(dst + n, cap - (size_t)n,
                     ",\"card\":{\"bytes\":%llu,\"type\":\"%s\"",
                     (unsigned long long)st->card.bytes, ctype);
        if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
        n += m;

        if (st->card.cid_ok) {
            char oem_raw[4], name_raw[8], oem_esc[12], name_esc[20];
            clean_cid_str(oem_raw, sizeof oem_raw, st->card.oem, 2u);
            clean_cid_str(name_raw, sizeof name_raw, st->card.name, 5u);
            api_json_escape(oem_esc, sizeof oem_esc, oem_raw);
            api_json_escape(name_esc, sizeof name_esc, name_raw);
            m = snprintf(dst + n, cap - (size_t)n,
                         ",\"cid\":{\"mid\":%u,\"oem\":\"%s\",\"name\":\"%s\",\"rev\":\"%u.%u\","
                         "\"serial\":\"0x%08lx\",\"date\":\"%04u-%02u\"}",
                         (unsigned)st->card.mid, oem_esc, name_esc,
                         (unsigned)st->card.rev_major, (unsigned)st->card.rev_minor,
                         (unsigned long)st->card.serial,
                         (unsigned)st->card.year, (unsigned)st->card.month);
            if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
            n += m;
        }
        m = snprintf(dst + n, cap - (size_t)n,
                     "},\"defaults\":{\"fs\":\"%s\",\"cluster\":{\"fat32\":%lu,\"exfat\":%lu},\"align\":%lu}",
                     sd_fmt_fs_name(dfs),
                     (unsigned long)sd_fmt_default_cluster(SD_FMT_FAT32, st->card.bytes),
                     (unsigned long)sd_fmt_default_cluster(SD_FMT_EXFAT, st->card.bytes),
                     (unsigned long)sd_fmt_default_align(st->card.bytes) * 512u);
        if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
        n += m;
    } else {
        m = snprintf(dst + n, cap - (size_t)n, ",\"card\":null");
        if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
        n += m;
    }

    m = snprintf(dst + n, cap - (size_t)n,
                 ",\"options\":{\"fat32\":[4096,8192,16384,32768,65536],"
                 "\"exfat\":[4096,8192,16384,32768,65536,131072,262144,524288,1048576]}");
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    return n + m;
}

int sd_status_fmt_json(char *dst, size_t cap, const sd_status_info_t *st) {
    if (!dst || cap == 0u || !st) { return -1; }
    const char *state = st->state && st->state[0] ? st->state : "none";
    const char *fs = st->fs && st->fs[0] ? st->fs : "-";
    const char *btype = st->bus.type && st->bus.type[0] ? st->bus.type : "-";

    int n = snprintf(dst, cap,
                     "{\"ok\":true,\"present\":%s,\"mounted\":%s,\"state\":\"%s\",\"fs\":\"%s\","
                     "\"total\":%llu,\"free\":%llu,\"bus\":{\"type\":\"%s\",\"width\":%u,\"clock_khz\":%lu,\"crc\":%s",
                     st->present ? "true" : "false",
                     st->mounted ? "true" : "false",
                     state, fs,
                     (unsigned long long)st->total_bytes,
                     (unsigned long long)st->free_bytes,
                     btype, (unsigned)st->bus.width,
                     (unsigned long)st->bus.clock_khz,
                     st->bus.crc ? "true" : "false");
    if (n < 0 || (size_t)n >= cap) { return -1; }

    int m;
    if (st->bus.dual) {
        const char *cfg = (st->bus.configured && st->bus.configured[0]) ? st->bus.configured : btype;
        bool reboot_req = (strcmp(cfg, btype) != 0);
        m = snprintf(dst + n, cap - (size_t)n,
                     ",\"configured\":\"%s\",\"modes\":[\"sdio\",\"spi\"],\"reboot_required\":%s},",
                     cfg, reboot_req ? "true" : "false");
    } else {
        m = snprintf(dst + n, cap - (size_t)n, "},");
    }
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    n += m;

    if (st->mounted && st->has_geom) {
        m = snprintf(dst + n, cap - (size_t)n,
                     "\"geom\":{\"sector_bytes\":%lu,\"sectors_per_cluster\":%lu,\"cluster_bytes\":%lu,"
                     "\"clusters\":%lu,\"fat_sectors\":%lu,\"n_fats\":%u},",
                     (unsigned long)st->geom.sector_bytes,
                     (unsigned long)st->geom.sectors_per_cluster,
                     (unsigned long)st->geom.cluster_bytes,
                     (unsigned long)st->geom.clusters,
                     (unsigned long)st->geom.fat_sectors,
                     (unsigned)st->geom.n_fats);
    } else {
        m = snprintf(dst + n, cap - (size_t)n, "\"geom\":null,");
    }
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    n += m;

    m = sd_format_part_fmt_json(dst + n, cap - (size_t)n, st);
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    n += m;

    char berr[96];
    api_json_escape(berr, sizeof berr, st->bench.error ? st->bench.error : "");
    m = snprintf(dst + n, cap - (size_t)n,
                 ",\"bench\":{\"state\":\"%s\",\"mb\":%lu,\"chunk\":%lu,\"done_kb\":%lu,"
                 "\"write_kBps\":%lu,\"read_kBps\":%lu,\"card_busy_max_us\":%lu,\"error\":\"%s\"}",
                 sd_fmt_state_name(st->bench.state),
                 (unsigned long)st->bench.mb,
                 (unsigned long)st->bench.chunk,
                 (unsigned long)st->bench.done_kb,
                 (unsigned long)st->bench.write_kbps,
                 (unsigned long)st->bench.read_kbps,
                 (unsigned long)st->bench.busy_max_us,
                 berr);
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    n += m;

    if (st->has_pins) {
        m = snprintf(dst + n, cap - (size_t)n,
                     ",\"pins\":{\"sck\":%d,\"mosi\":%d,\"miso\":%d,\"cs\":%d,\"cd\":%d,\"freq_khz\":%d}",
                     st->pins.sck, st->pins.mosi, st->pins.miso,
                     st->pins.cs, st->pins.cd, st->pins.freq_khz);
        if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
        n += m;
    }

    if (st->error && st->error[0]) {
        char eesc[128];
        api_json_escape(eesc, sizeof eesc, st->error);
        m = snprintf(dst + n, cap - (size_t)n, ",\"error\":\"%s\"", eesc);
        if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
        n += m;
    }

    if (st->extra_json && st->extra_json[0]) {
        m = snprintf(dst + n, cap - (size_t)n, "%s", st->extra_json);
        if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
        n += m;
    }

    m = snprintf(dst + n, cap - (size_t)n, "}");
    if (m < 0 || (size_t)(n + m) >= cap) { return -1; }
    return n + m;
}

int sd_state_fmt_json(char *dst, size_t cap, const sd_status_info_t *st) {
    if (!dst || cap == 0u || !st) { return -1; }
    int n = snprintf(dst, cap,
                     "{\"present\":%s,\"mounted\":%s,\"state\":\"%s\",\"fs\":\"%s\","
                     "\"total\":%llu,\"free\":%llu}",
                     st->present ? "true" : "false",
                     st->mounted ? "true" : "false",
                     (st->state && st->state[0]) ? st->state : "none",
                     (st->fs && st->fs[0]) ? st->fs : "-",
                     (unsigned long long)st->total_bytes,
                     (unsigned long long)st->free_bytes);
    if (n < 0 || (size_t)n >= cap) { return -1; }
    return n;
}
