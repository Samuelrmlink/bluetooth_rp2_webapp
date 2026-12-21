/* Host unit test for shared src/sd/sd_status_json.c and src/api/json_escape.c. */
#include <stdio.h>
#include <string.h>

#include "api/json_escape.h"
#include "sd/sd_status_json.h"

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(void) {
    /* 1. api_json_escape guards & RFC 8259 control escaping */
    char esc[32];
    CHECK(api_json_escape(NULL, 10, "hi") == 0);
    CHECK(api_json_escape(esc, 0, "hi") == 0);
    CHECK(api_json_escape(esc, sizeof esc, NULL) == 0 && esc[0] == '\0');
    CHECK(api_json_escape(esc, sizeof esc, "a\"b\\c\n\r\t\x01") > 0);
    CHECK(strcmp(esc, "a\\\"b\\\\c\\n\\r\\t\\u0001") == 0);

    /* 2. FAT32/exFAT default math & validation */
    const uint64_t GiB = 1024ULL * 1024ULL * 1024ULL;
    CHECK(sd_fmt_default_fs(16ULL * GiB) == SD_FMT_FAT32);
    CHECK(sd_fmt_default_fs(32ULL * GiB) == SD_FMT_FAT32);
    CHECK(sd_fmt_default_fs(64ULL * GiB) == SD_FMT_EXFAT);
    CHECK(sd_fmt_default_cluster(SD_FMT_FAT32, 32ULL * GiB) == 32768u);
    CHECK(sd_fmt_default_cluster(SD_FMT_EXFAT, 64ULL * GiB) == 131072u);
    CHECK(sd_fmt_default_cluster(SD_FMT_EXFAT, 512ULL * GiB) == 262144u);
    CHECK(sd_fmt_default_align(32ULL * GiB) == 8192u);
    CHECK(sd_fmt_default_align(64ULL * GiB) == 32768u);

    const char *why = NULL;
    CHECK(sd_fmt_cluster_ok(SD_FMT_FAT32, 32768u, 16ULL * GiB, &why));
    CHECK(!sd_fmt_cluster_ok(SD_FMT_FAT32, 12345u, 16ULL * GiB, &why) && why != NULL);
    CHECK(!sd_fmt_cluster_ok(SD_FMT_FAT32, 131072u, 16ULL * GiB, &why));
    CHECK(sd_fmt_cluster_ok(SD_FMT_EXFAT, 131072u, 64ULL * GiB, &why));
    CHECK(sd_fmt_est_sectors(SD_FMT_FAT32, 32768u, 16ULL * GiB) > 0u);
    CHECK(sd_fmt_est_sectors(SD_FMT_EXFAT, 131072u, 64ULL * GiB) > 0u);

    /* 3. Unmounted status JSON (with ESP pins + error) */
    sd_status_info_t st;
    memset(&st, 0, sizeof st);
    st.present = false;
    st.mounted = false;
    st.state = "none";
    st.fs = "-";
    st.bus.type = "spi";
    st.bus.width = 1;
    st.bus.clock_khz = 10000;
    st.format.available = true;
    st.has_pins = true;
    st.pins.sck = 8; st.pins.mosi = 10; st.pins.miso = 9; st.pins.cs = 2; st.pins.cd = -1; st.pins.freq_khz = 10000;
    st.error = "ESP_ERR_TIMEOUT";

    char js[1280];
    int n = sd_status_fmt_json(js, sizeof js, &st);
    CHECK(n > 0);
    CHECK(strstr(js, "\"ok\":true,\"present\":false,\"mounted\":false,\"state\":\"none\",\"fs\":\"-\"") != NULL);
    CHECK(strstr(js, "\"geom\":null") != NULL);
    CHECK(strstr(js, "\"card\":null") != NULL);
    CHECK(strstr(js, "\"pins\":{\"sck\":8,\"mosi\":10,\"miso\":9,\"cs\":2,\"cd\":-1,\"freq_khz\":10000}") != NULL);
    CHECK(strstr(js, "\"error\":\"ESP_ERR_TIMEOUT\"") != NULL);

    /* 4. Mounted SDXC card JSON + CID control-char sanitization + state event */
    memset(&st, 0, sizeof st);
    st.present = true;
    st.mounted = true;
    st.state = "ok";
    st.fs = "exfat";
    st.total_bytes = 64ULL * GiB;
    st.free_bytes = 40ULL * GiB;
    st.bus.type = "sdio";
    st.bus.width = 4;
    st.bus.clock_khz = 25000;
    st.bus.crc = true;
    st.has_geom = true;
    st.geom.sector_bytes = 512;
    st.geom.sectors_per_cluster = 256;
    st.geom.cluster_bytes = 131072;
    st.geom.clusters = 480000;
    st.geom.fat_sectors = 3800;
    st.geom.n_fats = 1;
    st.has_card = true;
    st.card.bytes = 64ULL * GiB;
    st.card.sdhc = true;
    st.card.cid_ok = true;
    st.card.mid = 3;
    memcpy(st.card.oem, "SD", 3);
    memcpy(st.card.name, "SC64G", 6);
    st.card.rev_major = 8;
    st.card.rev_minor = 0;
    st.card.serial = 0x12345678u;
    st.card.year = 2025;
    st.card.month = 11;
    st.format.available = true;
    st.format.state = SD_OP_STATE_IDLE;
    st.bench.state = SD_OP_STATE_DONE;
    st.bench.mb = 10;
    st.bench.chunk = 4096;
    st.bench.write_kbps = 2400;
    st.bench.read_kbps = 6100;
    st.extra_json = ",\"worker\":{\"xfers\":0}";

    n = sd_status_fmt_json(js, sizeof js, &st);
    CHECK(n > 0);
    CHECK(strstr(js, "\"mounted\":true,\"state\":\"ok\",\"fs\":\"exfat\"") != NULL);
    CHECK(strstr(js, "\"bus\":{\"type\":\"sdio\",\"width\":4,\"clock_khz\":25000,\"crc\":true}") != NULL);
    CHECK(strstr(js, "\"type\":\"SDXC\"") != NULL);
    CHECK(strstr(js, "\"name\":\"SC64G\"") != NULL);
    CHECK(strstr(js, "\"defaults\":{\"fs\":\"exfat\",\"cluster\":{\"fat32\":32768,\"exfat\":131072},\"align\":16777216}") != NULL);
    CHECK(strstr(js, "\"write_kBps\":2400,\"read_kBps\":6100") != NULL);
    CHECK(strstr(js, "\"worker\":{\"xfers\":0}}") != NULL);

    char ev[256];
    CHECK(sd_state_fmt_json(ev, sizeof ev, &st) > 0);
    CHECK(strstr(ev, "\"present\":true,\"mounted\":true,\"state\":\"ok\",\"fs\":\"exfat\"") != NULL);

    /* 5. Truncation detection */
    CHECK(sd_status_fmt_json(js, 32, &st) < 0);
    CHECK(sd_state_fmt_json(ev, 8, &st) < 0);

    printf("sd_status_json: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
