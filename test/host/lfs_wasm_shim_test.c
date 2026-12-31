/*
 * Host smoke test for tools/lfs_wasm_shim.c linked directly against
 * src/fs/littlefs/lfs.c + src/fs/littlefs/lfs_util.c.
 *
 * Verifies NOR-flash block device emulation (0xFF erase, bitwise-& prog),
 * formatting/mounting, nested directory creation (cfg/wifi.json, cfg/wireguard.json),
 * unmounting, remounting an existing image, and byte-for-byte readback.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_BLOCK_SIZE  4096u
#define TEST_BLOCK_COUNT 32u

static uint8_t s_flash[TEST_BLOCK_SIZE * TEST_BLOCK_COUNT];

/* Host implementations of the imported block device callbacks */
int bd_read(uint32_t block, uint32_t off, uint8_t *buf, uint32_t size) {
    if (block >= TEST_BLOCK_COUNT || off + size > TEST_BLOCK_SIZE) return -5;
    memcpy(buf, s_flash + (size_t)block * TEST_BLOCK_SIZE + off, size);
    return 0;
}

int bd_prog(uint32_t block, uint32_t off, const uint8_t *buf, uint32_t size) {
    if (block >= TEST_BLOCK_COUNT || off + size > TEST_BLOCK_SIZE) return -5;
    uint8_t *dst = s_flash + (size_t)block * TEST_BLOCK_SIZE + off;
    for (uint32_t i = 0; i < size; i++) {
        dst[i] &= buf[i];
    }
    return 0;
}

int bd_erase(uint32_t block) {
    if (block >= TEST_BLOCK_COUNT) return -5;
    memset(s_flash + (size_t)block * TEST_BLOCK_SIZE, 0xFF, TEST_BLOCK_SIZE);
    return 0;
}

extern uint8_t *lfs_shim_buf(void);
extern uint32_t lfs_shim_buf_size(void);
extern int lfs_shim_mount(uint32_t block_size, uint32_t block_count,
                          uint32_t read_size, uint32_t prog_size,
                          int32_t block_cycles, int format_if_needed);
extern int lfs_shim_write_file(const char *path, const uint8_t *data, uint32_t len);
extern int lfs_shim_read_file(const char *path, uint8_t *out, uint32_t cap);
extern int lfs_shim_unmount(void);

static int checks, failed;
#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { \
        failed++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
    } \
} while (0)

int main(void) {
    memset(s_flash, 0xFF, sizeof(s_flash));

    CHECK(lfs_shim_buf() != NULL && lfs_shim_buf_size() >= 65536u, "xfer buffer available");

    /* Mount blank flash without format -> should fail */
    CHECK(lfs_shim_mount(TEST_BLOCK_SIZE, TEST_BLOCK_COUNT, 256, 256, 500, 0) != 0,
          "blank flash mount fails without format_if_needed");

    /* Mount blank flash with format_if_needed=1 -> should succeed */
    CHECK(lfs_shim_mount(TEST_BLOCK_SIZE, TEST_BLOCK_COUNT, 256, 256, 500, 1) == 0,
          "format_if_needed mounts cleanly");

    const char *wifi_json = "{\"mode\":\"auto\",\"coex\":\"window\",\"ap_ssid\":\"BTGW-Setup\",\"ap_psk\":\"btgw-setup\",\"nets\":[{\"ssid\":\"Lab\",\"psk\":\"secret123\"}]}";
    const char *wg_json   = "{\"address\":\"10.255.255.30\",\"endpoint\":\"203.0.113.7\",\"endpoint_port\":51820}";
    const char *hn_json   = "{\"name\":\"btgw-factory\"}";

    CHECK(lfs_shim_write_file("cfg/wifi.json", (const uint8_t *)wifi_json, (uint32_t)strlen(wifi_json)) == 0,
          "write cfg/wifi.json");
    CHECK(lfs_shim_write_file("/cfg/wireguard.json", (const uint8_t *)wg_json, (uint32_t)strlen(wg_json)) == 0,
          "write /cfg/wireguard.json (leading slash stripped)");
    CHECK(lfs_shim_write_file("cfg/hostname.json", (const uint8_t *)hn_json, (uint32_t)strlen(hn_json)) == 0,
          "write cfg/hostname.json");
    CHECK(lfs_shim_unmount() == 0, "unmount after writes");

    /* Remount existing image with format_if_needed=0 and verify readback + overwrite */
    CHECK(lfs_shim_mount(TEST_BLOCK_SIZE, TEST_BLOCK_COUNT, 256, 256, 500, 0) == 0,
          "remount existing image");

    uint8_t rb[512];
    int n1 = lfs_shim_read_file("cfg/wifi.json", rb, sizeof(rb));
    CHECK(n1 == (int)strlen(wifi_json) && memcmp(rb, wifi_json, (size_t)n1) == 0,
          "readback cfg/wifi.json matches");

    int n2 = lfs_shim_read_file("cfg/wireguard.json", rb, sizeof(rb));
    CHECK(n2 == (int)strlen(wg_json) && memcmp(rb, wg_json, (size_t)n2) == 0,
          "readback cfg/wireguard.json matches");

    /* Inject/overwrite cfg/hostname.json on existing image */
    const char *hn2 = "{\"name\":\"btgw-patched\"}";
    CHECK(lfs_shim_write_file("cfg/hostname.json", (const uint8_t *)hn2, (uint32_t)strlen(hn2)) == 0,
          "overwrite cfg/hostname.json");
    CHECK(lfs_shim_unmount() == 0, "unmount after overwrite");

    CHECK(lfs_shim_mount(TEST_BLOCK_SIZE, TEST_BLOCK_COUNT, 256, 256, 500, 0) == 0,
          "final remount");
    int n3 = lfs_shim_read_file("cfg/hostname.json", rb, sizeof(rb));
    CHECK(n3 == (int)strlen(hn2) && memcmp(rb, hn2, (size_t)n3) == 0,
          "readback overwritten cfg/hostname.json matches");
    CHECK(lfs_shim_unmount() == 0, "final unmount");

    printf("%d/%d checks passed\n", checks - failed, checks);
    return failed ? 1 : 0;
}
