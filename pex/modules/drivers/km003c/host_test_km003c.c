/* Host unit test suite for km003c.pex wire codec, AES-128-ECB, CRC-32,
 * auth, ADCQUEUE, zero-alloc streaming PDPACKET, LOGMETADATA, ZLP boundary
 * handling, streaming .mencrypt DFU parser, HW 2.1/2.4 compat, and PDTEST/QCTEST.
 *
 * Build & run:
 *   cc -Wall -Wextra -Werror -std=c11 -DKM003C_HOST_TEST \
 *      -I pex/modules/drivers/km003c \
 *      pex/modules/drivers/km003c/host_test_km003c.c \
 *      pex/modules/drivers/km003c/km_packet.c \
 *      pex/modules/drivers/km003c/km_crypto.c \
 *      pex/modules/drivers/km003c/km_auth.c \
 *      pex/modules/drivers/km003c/km003c_trigger.c \
 *      -o /tmp/host_test_km003c && /tmp/host_test_km003c
 */
#include "km_wire.h"
#include "km_packet.h"
#include "km_crypto.h"
#include "km_auth.h"
#include "km003c_trigger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_fail++; \
        return; \
    } \
} while (0)

#define RUN_TEST(fn) do { \
    int before = g_fail; \
    fn(); \
    if (g_fail == before) { \
        g_pass++; \
        printf("PASS %s\n", #fn); \
    } \
} while (0)

/* ---- 1. Framing, Extended Headers, SET_DATA, DFU Packets ----------------- */

static void test_ctrl_pack_unpack(void) {
    uint8_t b[4];
    km_ctrl_pack(b, KM_PKT_GET_DATA, 0x42u, KM_ATTR_ADCQUEUE | KM_ATTR_PDPACKET);
    CHECK(b[0] == KM_PKT_GET_DATA);
    CHECK(b[1] == 0x42u);

    uint8_t type = 0, id = 0;
    uint16_t attr = 0;
    int res = -1;
    km_ctrl_unpack(b, &type, &id, &attr, &res);
    CHECK(type == KM_PKT_GET_DATA);
    CHECK(id == 0x42u);
    CHECK(attr == (KM_ATTR_ADCQUEUE | KM_ATTR_PDPACKET));
    CHECK(res == 0);

    /* Reserved bit (bit 7 of byte 0) */
    b[0] |= 0x80u;
    km_ctrl_unpack(b, &type, &id, &attr, &res);
    CHECK(res == 1);
    CHECK(attr == (KM_ATTR_ADCQUEUE | KM_ATTR_PDPACKET));
}

static void test_pkt_parse_chained_ext_and_flags(void) {
    /* PUTDATA (0x41) with chained extended headers:
     *   ext0: attr = ADCQUEUE (0x0002), next = 1, size = 20
     *   ext1: attr = PDPACKET (0x0010), next = 0, size = 12
     * Total payload after 4 B data header: 4 + 20 + 4 + 12 = 40 B -> 10 words */
    uint8_t buf[4 + 4 + 20 + 4 + 12];
    memset(buf, 0, sizeof(buf));
    /* Data header: type=0x41, id=7, encrypted=1 (bit 16 -> b[2] bit 0), words=10 (bits 22..31) */
    uint32_t hdr = (uint32_t)KM_PKT_PUTDATA | (7u << 8) | (1u << 16) | (10u << 22);
    km_put_u32le(buf, hdr);

    /* ext0: attr=KM_ATTR_ADCQUEUE (bits 0..14), next=1 (bit 15), chunk=1 (bits 16..21), size=20 (bits 22..31) */
    uint32_t ext0 = (uint32_t)KM_ATTR_ADCQUEUE | (1u << 15) | (1u << 16) | (20u << 22);
    km_put_u32le(buf + 4, ext0);
    buf[8] = 0xAAu;

    /* ext1: attr=KM_ATTR_PDPACKET, next=0, size=12 (bits 22..31) */
    uint32_t ext1 = (uint32_t)KM_ATTR_PDPACKET | (12u << 22);
    km_put_u32le(buf + 28, ext1);
    buf[32] = 0xBBu;

    struct km_raw_pkt pkt;
    size_t used = 0;
    CHECK(km_pkt_parse(buf, sizeof(buf), &used, &pkt) == KM_PARSE_OK);
    CHECK(used == sizeof(buf));
    CHECK(pkt.type == KM_PKT_PUTDATA);
    CHECK(pkt.id == 7u);
    CHECK(pkt.encrypted == true);
    CHECK(pkt.n_logical == 2);
    CHECK(pkt.logical[0].attribute == KM_ATTR_ADCQUEUE);
    CHECK(pkt.logical[0].payload_len == 20u);
    CHECK(pkt.logical[0].payload[0] == 0xAAu);
    CHECK(pkt.logical[1].attribute == KM_ATTR_PDPACKET);
    CHECK(pkt.logical[1].payload_len == 12u);
    CHECK(pkt.logical[1].payload[0] == 0xBBu);

    /* Truncated buffer -> KM_PARSE_NEED_MORE */
    CHECK(km_pkt_parse(buf, sizeof(buf) - 1u, &used, &pkt) == KM_PARSE_NEED_MORE);
    CHECK(km_pkt_parse(buf, 3u, &used, &pkt) == KM_PARSE_NEED_MORE);
}

static void test_pkt_parse_logmetadata_whole_rest(void) {
    /* LOGMETADATA ignores the 10-bit size field and spans the remainder of the packet */
    uint8_t buf[4 + 4 + 48 * 2];
    memset(buf, 0, sizeof(buf));
    uint32_t words = (uint32_t)((sizeof(buf) - 4u) / 4u);
    km_put_u32le(buf, (uint32_t)KM_PKT_PUTDATA | (3u << 8) | (words << 22));
    /* Put a bogus small size=4 in ext header; parser must use whole rest (96 B) */
    km_put_u32le(buf + 4, (uint32_t)KM_ATTR_LOGMETADATA | (4u << 16));
    buf[8] = 'R';

    struct km_raw_pkt pkt;
    size_t used = 0;
    CHECK(km_pkt_parse(buf, sizeof(buf), &used, &pkt) == KM_PARSE_OK);
    CHECK(pkt.n_logical == 1);
    CHECK(pkt.logical[0].attribute == KM_ATTR_LOGMETADATA);
    CHECK(pkt.logical[0].payload_len == 96u);
    CHECK(pkt.logical[0].payload[0] == 'R');
}

static void test_build_set_data_and_dfu_pkts(void) {
    uint8_t out[64];
    const uint8_t payload[4] = {0, 0, 0, 0};
    size_t n = km_build_set_data(out, sizeof(out), KM_ATTR_RECORD_DIR_W, payload, 4u, 0x2au);
    CHECK(n == 12u);
    /* Exact wire header bytes from km_packet_test.c: 48 2a c0 03 28 00 00 0d
     * for 52 B payload (1 dir entry 48 B + 4 B zero terminator), attr 0x0028, tid 0x2a */
    uint8_t dir1[52];
    memset(dir1, 0x11, sizeof(dir1));
    n = km_build_set_data(out, sizeof(out), KM_ATTR_RECORD_DIR_W, dir1, sizeof(dir1), 0x2au);
    CHECK(n == 60u);
    const uint8_t expect_hdr[8] = {0x48u, 0x2au, 0xc0u, 0x03u, 0x28u, 0x00u, 0x00u, 0x0du};
    CHECK(memcmp(out, expect_hdr, 8u) == 0);
    CHECK(memcmp(out + 8, dir1, sizeof(dir1)) == 0);

    /* Refuse payload > 1020 bytes (10-bit size field overflow) */
    uint8_t big[1024];
    memset(big, 0, sizeof(big));
    uint8_t big_out[1040];
    CHECK(km_build_set_data(big_out, sizeof(big_out), KM_ATTR_RECORD_DIR_W, big, 1024u, 1u) == 0u);

    /* Bootloader HEAD (0x40, 20 B) */
    uint8_t head[KM_DFU_HEAD_PKT_LEN];
    km_build_head(head, 0x15u);
    CHECK(head[0] == KM_PKT_HEAD);
    CHECK(head[1] == 0x15u);
    CHECK(km_u32le(head) == ((uint32_t)KM_PKT_HEAD | (0x15u << 8) | (4u << 22)));

    /* Bootloader DFU_START (0x42, 68 B) */
    uint8_t start[KM_DFU_START_PKT_LEN];
    km_build_dfu_start(start, 0x03u, KM_DFU_APP_START, 0x12340u, 0xDEADBEEFu,
                       "KM003C", "1.9.9", "2026.01.01", 0xCAFEBABEu);
    CHECK(start[0] == KM_PKT_DFU_START);
    CHECK(start[1] == 0x03u);
    CHECK(start[2] == 0x00u);
    CHECK(start[3] == 0x04u);
    CHECK(km_u32le(start + 4 + 0x00) == KM_DFU_APP_START);
    CHECK(km_u32le(start + 4 + 0x04) == KM_DFU_APP_START + 0x12340u);
    CHECK(km_u32le(start + 4 + 0x08) == 0x12340u);
    CHECK(km_u32le(start + 4 + 0x0c) == 0xDEADBEEFu);
    CHECK(strcmp((const char *)(start + 4 + 0x10), "KM003C") == 0);
    CHECK(strcmp((const char *)(start + 4 + 0x1c), "1.9.9") == 0);
    CHECK(strcmp((const char *)(start + 4 + 0x28), "2026.01.01") == 0);
    CHECK(km_u32le(start + 4 + 0x34) == 0xCAFEBABEu);
}

/* ---- 2. AES-128-ECB (FIPS-197) & IEEE CRC-32 ----------------------------- */

static void test_aes128_fips197_and_km_keys(void) {
    /* FIPS-197 Appendix C.1 AES-128 test vector */
    const uint8_t key_c1[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
    };
    const uint8_t pt_c1[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
    };
    const uint8_t ct_c1[16] = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a
    };
    uint8_t buf[16];
    memcpy(buf, pt_c1, 16);
    km_aes_ecb(key_c1, buf, 16, 1);
    CHECK(memcmp(buf, ct_c1, 16) == 0);
    km_aes_ecb(key_c1, buf, 16, 0);
    CHECK(memcmp(buf, pt_c1, 16) == 0);

    /* FIPS-197 Appendix B AES-128 test vector */
    const uint8_t key_b[16] = {
        0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
        0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c
    };
    const uint8_t pt_b[16] = {
        0x32, 0x43, 0xf6, 0xa8, 0x88, 0x5a, 0x30, 0x8d,
        0x31, 0x31, 0x98, 0xa2, 0xe0, 0x37, 0x07, 0x34
    };
    const uint8_t ct_b[16] = {
        0x39, 0x25, 0x84, 0x1d, 0x02, 0xdc, 0x09, 0xfb,
        0xdc, 0x11, 0x85, 0x97, 0x19, 0x6a, 0x0b, 0x32
    };
    memcpy(buf, pt_b, 16);
    km_aes_ecb(key_b, buf, 16, 1);
    CHECK(memcmp(buf, ct_b, 16) == 0);
    km_aes_ecb(key_b, buf, 16, 0);
    CHECK(memcmp(buf, pt_b, 16) == 0);

    /* Multi-block round-trip across all 3 KM003C keys */
    const uint8_t *keys[3] = { KM_KEY_MEMORY, KM_KEY_STREAM_ENC, KM_KEY_STREAM_DEC };
    for (int k = 0; k < 3; k++) {
        uint8_t orig[48], work[48];
        for (size_t i = 0; i < sizeof(orig); i++) {
            orig[i] = (uint8_t)((i * 37u + (unsigned)k * 13u) & 0xffu);
        }
        memcpy(work, orig, sizeof(work));
        km_aes_ecb(keys[k], work, sizeof(work), 1);
        CHECK(memcmp(work, orig, sizeof(work)) != 0);
        km_aes_ecb(keys[k], work, sizeof(work), 0);
        CHECK(memcmp(work, orig, sizeof(work)) == 0);
    }
}

static void test_crc32_vectors(void) {
    const uint8_t check_str[] = "123456789";
    CHECK(km_crc32(check_str, 9u) == 0xCBF43926u);
    CHECK(km_crc32(check_str, 0u) == 0x00000000u);
}

/* ---- 3. Auth, Memory Read & Info Blocks ---------------------------------- */

static void test_memory_read_confirm_and_decrypt(void) {
    uint8_t req[36];
    km_build_memory_read(req, KM_ADDR_DEVICE_INFO, 64u, 0x09u);
    CHECK(req[0] == KM_PKT_MEMORY_READ);
    CHECK(req[1] == 0x09u);
    /* Validate 20-byte plaintext confirm packet from meter */
    uint8_t conf[20];
    conf[0] = (uint8_t)KM_PKT_MEMORY_READ;
    conf[1] = 0x09u;
    conf[2] = 0x01u; /* encrypted bit set */
    conf[3] = 0x01u;
    km_put_u32le(conf + 4, KM_ADDR_DEVICE_INFO);
    km_put_u32le(conf + 8, 64u);
    km_put_u32le(conf + 12, 0xFFFFFFFFu);
    km_put_u32le(conf + 16, km_crc32(conf + 4, 12u));
    CHECK(km_validate_memory_confirm(conf, sizeof(conf), 0x09u, KM_ADDR_DEVICE_INFO, 64u) == 0);
    /* Wrong TID -> fail */
    CHECK(km_validate_memory_confirm(conf, sizeof(conf), 0x0Au, KM_ADDR_DEVICE_INFO, 64u) != 0);
    /* Wrong address -> fail */
    CHECK(km_validate_memory_confirm(conf, sizeof(conf), 0x09u, KM_ADDR_FIRMWARE, 64u) != 0);
    /* Corrupt CRC -> fail */
    conf[19] ^= 0x01u;
    CHECK(km_validate_memory_confirm(conf, sizeof(conf), 0x09u, KM_ADDR_DEVICE_INFO, 64u) != 0);

    /* Encrypt + decrypt 12-byte HWID (padded to 16 B on wire) */
    uint8_t cipher[16] = {1,2,3,4,5,6,7,8,9,10,11,12,0,0,0,0};
    uint8_t expect[12];
    memcpy(expect, cipher, 12);
    km_aes_ecb(KM_KEY_MEMORY, cipher, 16, 1);

    uint8_t plain[16];
    size_t plen = 0;
    CHECK(km_decrypt_memory(cipher, 16u, 12u, plain, &plen) == 0);
    CHECK(plen == 12u);
    CHECK(memcmp(plain, expect, 12u) == 0);
}

static void test_streaming_auth_and_info_parsers(void) {
    const uint8_t hwid[12] = {0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc};
    const uint8_t nonce[12] = {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c};
    uint8_t req[36];
    km_build_streaming_auth(req, hwid, 0x12u, 0x1122334455667788ull, nonce);
    CHECK(req[0] == KM_PKT_STREAMING_AUTH);
    CHECK(req[1] == 0x12u);

    /* Decrypt body with KM_KEY_STREAM_ENC to verify exact wire structure:
     * [0..7]=now_ms, [8..19]=hwid, [20..31]=nonce */
    uint8_t body[32];
    memcpy(body, req + 4, 32u);
    km_aes_ecb(KM_KEY_STREAM_ENC, body, 32u, 0);
    CHECK(km_u32le(body + 0) == 0x55667788u);
    CHECK(km_u32le(body + 4) == 0x11223344u);
    CHECK(memcmp(body + 8, hwid, 12u) == 0);
    CHECK(memcmp(body + 20, nonce, 12u) == 0);

    /* Build mock STREAMING_AUTH reply: id=0, attr bit 0=1, auth_level=2 in bits 1..2 -> attr = 0x0005 */
    uint8_t resp[36];
    memset(resp, 0, sizeof(resp));
    resp[0] = (uint8_t)KM_PKT_STREAMING_AUTH;
    resp[1] = 0u;
    resp[2] = 0x05u; /* bit0=1 (ok), (0x05>>1)&3 = 2 */
    resp[3] = 0x02u;

    int level = -1;
    CHECK(km_parse_streaming_auth_response(resp, sizeof(resp), &level) == 0);
    CHECK(level == 2);

    /* Info block parsers & km_hw_gen */
    uint8_t devblk[64];
    memset(devblk, 0, sizeof(devblk));
    memcpy(devblk + 0x10, "KM003C", 6);
    memcpy(devblk + 0x1C, "2.4", 3);
    memcpy(devblk + 0x28, "2025.06.01", 10);
    char model[24], hw[16], mfg[24];
    km_parse_device_info(devblk, model, sizeof(model), hw, sizeof(hw), mfg, sizeof(mfg));
    CHECK(strcmp(model, "KM003C") == 0);
    CHECK(strcmp(hw, "2.4") == 0);
    CHECK(strcmp(mfg, "2025.06.01") == 0);

    CHECK(km_hw_gen("2.1") == 1);
    CHECK(km_hw_gen("2.3") == 1);
    CHECK(km_hw_gen("2.4") == 2);
    CHECK(km_hw_gen("3.0") == 2);
    CHECK(km_hw_gen("") == 0);
    CHECK(km_hw_gen(NULL) == 0);
}

/* ---- 4. ADCQUEUE, Timestamping & 128-bit Integer Energy ------------------ */

static void test_adcqueue_and_energy(void) {
    uint8_t raw[KM_ADCQUEUE_SAMPLE * 2];
    memset(raw, 0, sizeof(raw));

    /* Sample 0: seq=0xFFFF, V=5000000 uV, I=-1250000 uA, CC1=500, CC2=100, DP=600, DM=300 */
    km_put_u16le(raw + 0, 0xFFFFu);
    km_put_u16le(raw + 2, 0x0001u);
    km_put_u32le(raw + 4, (uint32_t)5000000);
    km_put_u32le(raw + 8, (uint32_t)(int32_t)-1250000);
    km_put_u16le(raw + 12, 500u);
    km_put_u16le(raw + 14, 100u);
    km_put_u16le(raw + 16, 600u);
    km_put_u16le(raw + 18, 300u);

    /* Sample 1: seq=0x0000 (wrapped by 1 tick at 1000 SPS), V=20000000 uV, I=5000000 uA */
    uint8_t *s1 = raw + KM_ADCQUEUE_SAMPLE;
    km_put_u16le(s1 + 0, 0x0000u);
    km_put_u16le(s1 + 2, 0x0002u);
    km_put_u32le(s1 + 4, (uint32_t)20000000);
    km_put_u32le(s1 + 8, (uint32_t)5000000);
    km_put_u16le(s1 + 12, 5000u);
    km_put_u16le(s1 + 14, 0u);
    km_put_u16le(s1 + 16, 2700u);
    km_put_u16le(s1 + 18, 2000u);

    struct km_adc_sample out[4];
    int n = 0;

    /* At 2 SPS -> aux LSB is 100 uV */
    CHECK(km_adcqueue_parse(raw, sizeof(raw), KM_RATE_2, out, 4, &n) == 0);
    CHECK(n == 2);
    CHECK(out[0].vbus_uv == 5000000);
    CHECK(out[0].i_ua == -1250000);
    CHECK(out[0].cc1_uv == 50000);
    CHECK(out[0].dp_uv == 60000);

    /* At 10/50/1000 SPS -> aux LSB is 1000 uV */
    CHECK(km_adcqueue_parse(raw, sizeof(raw), KM_RATE_1000, out, 4, &n) == 0);
    CHECK(out[1].cc1_uv == 5000000);
    CHECK(out[1].dp_uv == 2700000);
    CHECK(out[1].dm_uv == 2000000);

    /* Batch timestamping across uint16_t wraparound */
    km_stamp_adc_batch(out, 2, 10000000ull);
    CHECK(out[1].t_us == 10000000ull);
    CHECK(out[0].t_us == 9999000ull);

    /* Invalid payload length */
    CHECK(km_adcqueue_parse(raw, 19u, KM_RATE_10, out, 4, &n) != 0);

    /* Exact 128-bit integer energy accumulator:
     * 10 V * 1 A for 3600 s (3,600,000,000 us) = 10 Wh = 10,000,000,000 nWh */
    km_energy_accum_t acc = {0, 0};
    int64_t nwh = km_energy_step(&acc, 10000000, 1000000, 3600000000ull);
    CHECK(nwh == 10000000000ll);

    /* Negative discharge crossing zero: -20 V * 1 A for 3600 s = -20 Wh -> net -10 Wh */
    nwh = km_energy_step(&acc, 20000000, -1000000, 3600000000ull);
    CHECK(nwh == -10000000000ll);

    /* Charge helper (vbus = 1,000,000 uV): 2 A for 3600 s = 2 Ah = 2,000,000,000 nAh */
    km_energy_accum_t qacc = {0, 0};
    int64_t nah = km_energy_step(&qacc, 1000000, 2000000, 3600000000ull);
    CHECK(nah == 2000000000ll);

    /* >2^64 intermediate accumulation: 20 V * 5 A = 100 W for 10 hours = 1000 Wh = 10^12 nWh */
    km_energy_accum_t big_acc = {0, 0};
    for (int h = 0; h < 10; h++) {
        nwh = km_energy_step(&big_acc, 20000000, 5000000, 3600000000ull);
    }
    CHECK(nwh == 1000000000000ll);
}

/* ---- 5. Zero-Alloc Streaming PDPACKET Parser ----------------------------- */

struct pd_cap_ctx {
    int count;
    struct {
        uint64_t t_us;
        uint32_t dev_ms;
        uint8_t  kind;
        uint8_t  sop;
        uint8_t  ev;
        uint8_t  tx;
        uint16_t len;
        uint8_t  first2[2];
    } items[12];
};

static void pd_capture_cb(void *ctx, const km_pd_record_t *r) {
    struct pd_cap_ctx *c = (struct pd_cap_ctx *)ctx;
    if (c->count < 12) {
        int i = c->count;
        c->items[i].t_us = r->t_us;
        c->items[i].dev_ms = r->dev_ms;
        c->items[i].kind = r->kind;
        c->items[i].sop = r->sop;
        c->items[i].ev = r->ev;
        c->items[i].tx = r->tx;
        c->items[i].len = r->data_len;
        c->items[i].first2[0] = (r->data && r->data_len >= 1) ? r->data[0] : 0;
        c->items[i].first2[1] = (r->data && r->data_len >= 2) ? r->data[1] : 0;
    }
    c->count++;
}

static size_t append_pd_event(uint8_t *dst, uint32_t ts_ms, uint8_t size_flag, uint8_t ev) {
    /* KM003C 6-byte event record: size_flag (len-1 in bits 0..5, tx in bit 6) | ts32 (4 B LE) | ev */
    dst[0] = size_flag;
    km_put_u32le(dst + 1, ts_ms);
    dst[5] = ev;
    return 6u;
}

static size_t append_pd_msg(uint8_t *dst, uint32_t ts_ms, uint8_t sop,
                            const uint8_t *wire, uint8_t wire_len) {
    /* Message record: size_flag = 0x80 | (wire_len + 5), ts32 (4 B LE), sop, wire[wire_len] */
    dst[0] = (uint8_t)(0x80u | ((wire_len + 5u) & 0x3fu));
    km_put_u32le(dst + 1, ts_ms);
    dst[5] = sop;
    memcpy(dst + 6, wire, wire_len);
    return (size_t)wire_len + 6u;
}

static void test_pd_streaming_parser(void) {
    uint8_t buf[256];
    memset(buf, 0, sizeof(buf));
    struct pd_cap_ctx cap;
    int n = 0;

    /* Too short (< 12 B) -> error */
    CHECK(km_pd_parse_stream(buf, 11u, 1000000ull, pd_capture_cb, &cap, &n) != 0);

    /* Status-only (12 B) -> 0 records */
    memset(&cap, 0, sizeof(cap));
    CHECK(km_pd_parse_stream(buf, KM_PD_STATUS_SIZE, 1000000ull, pd_capture_cb, &cap, &n) == 0);
    CHECK(n == 0 && cap.count == 0);

    /* Stream multiple events + SOP / SOP' PD messages */
    size_t pos = KM_PD_STATUS_SIZE;
    pos += append_pd_event(buf + pos, 100u, 0x45u, KM_PD_EV_ATTACH);       /* RX attach */
    pos += append_pd_event(buf + pos, 105u, 0x45u, KM_PD_EV_DETACH);       /* detach */
    pos += append_pd_event(buf + pos, 110u, 0x45u, KM_PD_EV_HARD_RESET);   /* hard reset */
    pos += append_pd_event(buf + pos, 115u, 0x45u, KM_PD_EV_CABLE_RESET);  /* cable reset */
    pos += append_pd_event(buf + pos, 120u, 0x45u, KM_PD_EV_ERROR);        /* error */
    pos += append_pd_event(buf + pos, 125u, 0x45u, 0x09u);                 /* other */

    const uint8_t goodcrc[2] = {0x41u, 0x00u};
    const uint8_t src_cap[6] = {0xA1u, 0x11u, 0x2Cu, 0x91u, 0x01u, 0x08u};
    pos += append_pd_msg(buf + pos, 130u, 0x00u, goodcrc, 2u); /* SOP */
    pos += append_pd_msg(buf + pos, 140u, 0x01u, src_cap, 6u); /* SOP' */

    memset(&cap, 0, sizeof(cap));
    CHECK(km_pd_parse_stream(buf, pos, 5000000ull, pd_capture_cb, &cap, &n) == 0);
    CHECK(n == 8 && cap.count == 8);
    CHECK(cap.items[0].kind == KM_PD_CONNECT && cap.items[0].dev_ms == 100u);
    CHECK(cap.items[1].kind == KM_PD_DISCONNECT && cap.items[1].dev_ms == 105u);
    CHECK(cap.items[2].kind == KM_PD_HARD_RESET);
    CHECK(cap.items[3].kind == KM_PD_CABLE_RESET);
    CHECK(cap.items[4].kind == KM_PD_ERROR);
    CHECK(cap.items[5].kind == KM_PD_OTHER && cap.items[5].ev == 0x09u);
    CHECK(cap.items[6].kind == KM_PD_MSG && cap.items[6].sop == 0u && cap.items[6].len == 2u);
    CHECK(cap.items[6].first2[0] == 0x41u && cap.items[6].first2[1] == 0x00u);
    CHECK(cap.items[7].kind == KM_PD_MSG && cap.items[7].sop == 1u && cap.items[7].len == 6u);
    CHECK(cap.items[7].first2[0] == 0xA1u && cap.items[7].first2[1] == 0x11u);
    /* Verify relative host timestamp progression (100 ms -> 140 ms = +40,000 us) */
    CHECK(cap.items[7].t_us - cap.items[0].t_us == 40000ull);

    /* Truncated trailing message -> error */
    CHECK(km_pd_parse_stream(buf, pos - 2u, 5000000ull, pd_capture_cb, &cap, &n) != 0);
}

/* ---- 6. Offline Recording Directory & Stored Samples --------------------- */

static void test_offline_dir_and_samples(void) {
    uint8_t entry_raw[KM_RECORD_ENTRY];
    memset(entry_raw, 0, sizeof(entry_raw));
    /* Unterminated 16-char ASCII name */
    memcpy(entry_raw, "RECORDING_000001", 16u);
    entry_raw[0x11] = 2u; /* 2 s interval -> 2000 ms */
    km_put_u16le(entry_raw + 0x12, 128u);
    km_put_u32le(entry_raw + 0x18, 256u);
    km_put_u32le(entry_raw + 0x1c, 450000u);
    km_put_u32le(entry_raw + 0x20, 2250000u);
    km_put_u32le(entry_raw + 0x24, 0x00020000u);

    km_offline_entry_t e;
    uint32_t foff = 0;
    CHECK(km_parse_record_entry(entry_raw, &e, &foff) == 0);
    CHECK(strcmp(e.name, "RECORDING_000001") == 0);
    CHECK(e.points == 128u);
    CHECK(e.interval_ms == 2000u);
    CHECK(e.duration_s == 256u);
    CHECK(e.charge_uah == 450000);
    CHECK(e.energy_uwh == 2250000);
    CHECK(e.native_bytes == 128u * KM_RECORD_SAMPLE);
    CHECK(foff == 0x00020000u);

    /* Empty slot (points == 0) rejected */
    km_put_u16le(entry_raw + 0x12, 0u);
    CHECK(km_parse_record_entry(entry_raw, &e, &foff) != 0);

    /* 16-byte stored sample with negative current */
    uint8_t sraw[KM_RECORD_SAMPLE];
    km_put_u32le(sraw + 0, (uint32_t)9000000);
    km_put_u32le(sraw + 4, (uint32_t)(int32_t)-2000000);
    km_put_u32le(sraw + 8, (uint32_t)(int32_t)-500);
    km_put_u32le(sraw + 12, (uint32_t)(int32_t)-4500);
    km_offline_sample_t samp;
    km_offline_sample_from_km003c(sraw, &samp);
    CHECK(samp.vbus_uv == 9000000);
    CHECK(samp.ibus_ua == -2000000);
    CHECK(samp.charge_uah == -500);
    CHECK(samp.energy_uwh == -4500);
}

/* ---- 7. ZLP Boundary Handling -------------------------------------------- */

static void test_zlp_boundary_handling(void) {
    km_zlp_state_t z;
    uint8_t dst[1024];
    uint8_t blk[64];
    memset(blk, 0x5Au, sizeof(blk));

    /* Case A: 64 B (exact multiple of 64) -> MUST drain trailing ZLP */
    km_zlp_init(&z, 64u, KM_BULK_MPS);
    CHECK(!z.done);
    CHECK(km_zlp_next_req_len(&z) == 64u);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 64u) == 0);
    CHECK(z.need_zlp == true && !z.done);
    CHECK(km_zlp_next_req_len(&z) == 64u); /* ZLP drain read */
    CHECK(km_zlp_on_chunk(&z, dst, NULL, 0u) == 1);
    CHECK(z.done == true);
    CHECK(km_zlp_next_req_len(&z) == 0u);

    /* Case B: 16 B (non-multiple) -> done immediately, no ZLP */
    km_zlp_init(&z, 16u, KM_BULK_MPS);
    CHECK(km_zlp_next_req_len(&z) == 64u);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 16u) == 1);
    CHECK(z.need_zlp == false && z.done == true);

    /* Case C: 1024 B offline window (16 x 64 B + trailing ZLP) */
    km_zlp_init(&z, 1024u, KM_BULK_MPS);
    for (int i = 0; i < 16; i++) {
        CHECK(km_zlp_next_req_len(&z) == 64u);
        CHECK(km_zlp_on_chunk(&z, dst, blk, 64u) == 0);
        CHECK(!z.done);
    }
    CHECK(z.need_zlp == true);
    CHECK(km_zlp_next_req_len(&z) == 64u);
    CHECK(km_zlp_on_chunk(&z, dst, NULL, 0u) == 1);
    CHECK(z.done == true);

    /* Case D: 80 B (64 + 16) -> no ZLP */
    km_zlp_init(&z, 80u, KM_BULK_MPS);
    CHECK(km_zlp_next_req_len(&z) == 64u);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 64u) == 0);
    CHECK(!z.done);
    CHECK(km_zlp_next_req_len(&z) == 64u);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 16u) == 1);
    CHECK(z.need_zlp == false && z.done == true);

    /* Case E: Non-zero bytes when expecting ZLP -> error */
    km_zlp_init(&z, 64u, KM_BULK_MPS);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 64u) == 0);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 4u) < 0);

    /* Case F: Premature short packet before expected -> error */
    km_zlp_init(&z, 128u, KM_BULK_MPS);
    CHECK(km_zlp_on_chunk(&z, dst, blk, 32u) < 0);
}

/* ---- 8. Streaming .mencrypt Parser & HW 2.1 vs 2.4 Compat ---------------- */

static void put_u32be(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xffu);
}

static size_t append_qt_str(uint8_t *dst, const char *s) {
    size_t n = strlen(s);
    put_u32be(dst, (uint32_t)(n * 2u)); /* UTF-16BE byte length */
    for (size_t i = 0; i < n; i++) {
        dst[4u + i * 2u] = 0u;
        dst[4u + i * 2u + 1u] = (uint8_t)s[i];
    }
    return 4u + n * 2u;
}

static void test_mencrypt_parser_and_hw_compat(void) {
    uint8_t img[512];
    size_t pos = 0;
    /* 12-entry Qt QStringList matching ChargerLAB .mencrypt layout:
     * [0..2]=header/meta, [3]=model, [4]=ver, [5]=date, [6]=crc_hex, [7]=size_dec, [8..11]=notes */
    put_u32be(img + pos, 12u); pos += 4u;
    pos += append_qt_str(img + pos, "hdr0");
    pos += append_qt_str(img + pos, "hdr1");
    pos += append_qt_str(img + pos, "hdr2");
    pos += append_qt_str(img + pos, "KM003C");
    pos += append_qt_str(img + pos, "1.9.9");
    pos += append_qt_str(img + pos, "2026.01.15");
    pos += append_qt_str(img + pos, "12345678"); /* hex CRC */
    pos += append_qt_str(img + pos, "65536");
    for (int i = 8; i < 12; i++) {
        pos += append_qt_str(img + pos, "ok");
    }
    /* QByteArray length = 65536 */
    put_u32be(img + pos, 65536u); pos += 4u;
    size_t expect_body_off = pos;
    img[pos++] = 0xDEu;
    img[pos++] = 0xADu;

    /* Feed byte-at-a-time */
    km_mencrypt_parser_t p;
    km_mencrypt_init(&p);
    size_t total_fed = 0;
    for (size_t i = 0; i < pos && p.state != KM_MQ_BODY && p.state != KM_MQ_ERR; i++) {
        size_t c = km_mencrypt_feed(&p, img + i, 1u);
        total_fed += c;
    }
    CHECK(p.state == KM_MQ_BODY);
    CHECK(total_fed == expect_body_off);
    CHECK(p.body_off == expect_body_off);
    CHECK(strcmp(p.model, "KM003C") == 0);
    CHECK(strcmp(p.version, "1.9.9") == 0);
    CHECK(strcmp(p.date, "2026.01.15") == 0);
    CHECK(p.crc == 0x12345678u);
    CHECK(p.declared_size == 65536u);
    CHECK(p.body_len == 65536u);
    CHECK(p.send_len == 65536u);

    /* Feed in 13-byte chunks */
    km_mencrypt_init(&p);
    size_t off = 0;
    while (off < pos && p.state != KM_MQ_BODY && p.state != KM_MQ_ERR) {
        size_t chunk = (pos - off > 13u) ? 13u : (pos - off);
        off += km_mencrypt_feed(&p, img + off, chunk);
    }
    CHECK(p.state == KM_MQ_BODY);
    CHECK(p.body_off == expect_body_off);

    /* HW 2.1 vs HW 2.4 compatibility checks */
    char err[64];
    CHECK(km_dfu_check_compat("KM003C", "2.1", "KM003C", "1.9.9", KM_LEGACY_APP_CEILING, err, sizeof(err)) == 0);
    CHECK(km_dfu_check_compat("KM003C", "2.1", "KM003C", "1.9.9", KM_LEGACY_APP_CEILING + 1u, err, sizeof(err)) < 0);
    CHECK(km_dfu_check_compat("KM003C", "2.4", "KM003C", "2.0.1", 0x78000u, err, sizeof(err)) == 0);
    CHECK(km_dfu_check_compat("KM003C", "2.4", "KM002C", "1.9.9", 65536u, err, sizeof(err)) < 0);
    CHECK(km_dfu_check_compat("KM003C", "2.4", "KM003C", "beta", 65536u, err, sizeof(err)) < 0);
}

/* ---- 9. Protocol Trigger (PDTEST / QCTEST) ------------------------------- */

static void test_protocol_trigger_parsers(void) {
    km_pdtest_req_t pd;
    km_qctest_req_t qc;
    uint8_t cmd[96];

    /* PDTEST ASCII forms */
    CHECK(km_trigger_parse_pdtest("MODE SNIFFER", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_MODE && pd.mode == KM_PDMODE_SNIFFER);
    CHECK(km_trigger_format_pd_cmd(&pd, cmd, sizeof(cmd)) > 0u);

    CHECK(km_trigger_parse_pdtest("MODE EMARKER", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_MODE && pd.mode == KM_PDMODE_EMARKER);

    CHECK(km_trigger_parse_pdtest("QUERY", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_QUERY);

    CHECK(km_trigger_parse_pdtest("CTRL 4100", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_CTRL && pd.data_len == 2u && pd.data[0] == 0x41u && pd.data[1] == 0x00u);
    CHECK(km_trigger_format_pd_cmd(&pd, cmd, sizeof(cmd)) > 0u);

    CHECK(km_trigger_parse_pdtest("DATA 0xA1112C910108", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_DATA && pd.data_len == 6u && pd.data[0] == 0xA1u && pd.data[5] == 0x08u);

    /* PDTEST JSON form */
    CHECK(km_trigger_parse_pdtest("{\"op\":\"MODE\",\"mode\":\"MONITOR\"}", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_MODE && pd.mode == KM_PDMODE_MONITOR);
    CHECK(km_trigger_parse_pdtest("{\"op\":\"CTRL\",\"hex\":\"41 00\"}", &pd) == 0);
    CHECK(pd.op == KM_PDTEST_CTRL && pd.data_len == 2u);

    /* PDTEST invalid inputs */
    CHECK(km_trigger_parse_pdtest("MODE BOGUS", &pd) < 0);
    CHECK(km_trigger_parse_pdtest("CTRL 123", &pd) < 0);
    CHECK(km_trigger_parse_pdtest("", &pd) < 0);

    /* QCTEST ASCII forms */
    CHECK(km_trigger_parse_qctest("SELECT QC2", &qc) == 0);
    CHECK(qc.op == KM_QCTEST_SELECT && qc.proto == KM_QC_QC2);
    CHECK(km_trigger_format_qc_cmd(&qc, cmd, sizeof(cmd)) > 0u);

    CHECK(km_trigger_parse_qctest("SELECT SCP", &qc) == 0);
    CHECK(qc.op == KM_QCTEST_SELECT && qc.proto == KM_QC_SCP);

    CHECK(km_trigger_parse_qctest("POLLSEL", &qc) == 0 && qc.op == KM_QCTEST_POLLSEL);
    CHECK(km_trigger_parse_qctest("TRIGGER", &qc) == 0 && qc.op == KM_QCTEST_TRIGGER);
    CHECK(km_trigger_parse_qctest("POLL", &qc) == 0 && qc.op == KM_QCTEST_POLL);
    CHECK(km_trigger_parse_qctest("VOLT 9000", &qc) == 0 && qc.op == KM_QCTEST_VOLT && qc.value == 9000);
    CHECK(km_trigger_parse_qctest("VOLT -200", &qc) == 0 && qc.op == KM_QCTEST_VOLT && qc.value == -200);
    CHECK(km_trigger_parse_qctest("AUTO", &qc) == 0 && qc.op == KM_QCTEST_AUTO);
    CHECK(km_trigger_parse_qctest("EXIT", &qc) == 0 && qc.op == KM_QCTEST_EXIT);

    /* QCTEST JSON form */
    CHECK(km_trigger_parse_qctest("{\"op\":\"SELECT\",\"proto\":\"AFC\"}", &qc) == 0);
    CHECK(qc.op == KM_QCTEST_SELECT && qc.proto == KM_QC_AFC);
    CHECK(km_trigger_parse_qctest("{\"op\":\"VOLT\",\"value\":12000}", &qc) == 0);
    CHECK(qc.op == KM_QCTEST_VOLT && qc.value == 12000);

    /* QCTEST invalid inputs */
    CHECK(km_trigger_parse_qctest("SELECT PD", &qc) < 0);
    CHECK(km_trigger_parse_qctest("VOLT 99999", &qc) < 0);
    CHECK(km_trigger_parse_qctest("VOLT", &qc) < 0);
}

/* ---- 10. KM003C State Machine, Stale-Auth Re-Auth, Retry/Reset & Diag ---- */
/* Minimal host PEX shim so we can exercise km003c_app.c directly on host. */
#define PEX_H
#define PEX_OK           0
#define PEX_EINVAL      (-1)
#define PEX_ENOMEM      (-2)
#define PEX_ENOTSUP     (-16)
#define PEX_ENOSPC      (-22)
#define PEX_INIT         1u
#define PEX_APP_RUN      3u
#define PEX_DEINIT       4u
#define PEX_APP_STOP     5u
#define PEX_LOG_ERR      0
#define PEX_LOG_WARN     1
#define PEX_LOG_INFO     2
#define PEX_TASK_DONE    0
#define PEX_TASK_AGAIN   1
#define PEX_WEAK_IMPORT(sym)
#define PEX_META_STR(k, v)
#define PEX_EXPORT(fn)
#define PEX_PTR_TABLE
#define pex_avail(sym)   1

typedef struct pex_mod pex_mod_t;
typedef struct pex_host { uint32_t size; } pex_host_t;
typedef int (*pex_task_fn)(void *arg);
typedef int (*pex_bus_op_fn)(void *arg, const char *params, char *reply, size_t cap);

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    err;
    uint8_t depth;
    uint8_t need_comma[16];
    char    close_ch[16];
} pex_jw_t;

static void jw_put(pex_jw_t *w, const char *s) {
    size_t n = strlen(s);
    if (w->len + n >= w->cap) { w->err = 1; return; }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}
static void jw_pfx(pex_jw_t *w, const char *k) {
    if (w->depth > 0 && w->need_comma[w->depth - 1]) { jw_put(w, ","); }
    if (w->depth > 0) { w->need_comma[w->depth - 1] = 1; }
    if (k) { jw_put(w, "\""); jw_put(w, k); jw_put(w, "\":"); }
}
static void pex_jw_init(pex_jw_t *w, char *buf, size_t cap) {
    memset(w, 0, sizeof(*w)); w->buf = buf; w->cap = cap; if (cap) buf[0] = '\0';
}
static void pex_jw_obj(pex_jw_t *w, const char *k) {
    jw_pfx(w, k); jw_put(w, "{");
    w->close_ch[w->depth] = '}'; w->need_comma[w->depth] = 0; w->depth++;
}
static void pex_jw_arr(pex_jw_t *w, const char *k) {
    jw_pfx(w, k); jw_put(w, "[");
    w->close_ch[w->depth] = ']'; w->need_comma[w->depth] = 0; w->depth++;
}
static void pex_jw_end(pex_jw_t *w) {
    if (w->depth == 0) { w->err = 1; return; }
    w->depth--;
    char c[2] = { w->close_ch[w->depth], 0 };
    jw_put(w, c);
}
static void pex_jw_str(pex_jw_t *w, const char *k, const char *v) {
    jw_pfx(w, k); jw_put(w, "\""); jw_put(w, v ? v : ""); jw_put(w, "\"");
}
static void pex_jw_int(pex_jw_t *w, const char *k, int64_t v) {
    char tmp[32]; snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    jw_pfx(w, k); jw_put(w, tmp);
}
static void pex_jw_bool(pex_jw_t *w, const char *k, int v) {
    jw_pfx(w, k); jw_put(w, v ? "true" : "false");
}
static int pex_jw_finish(pex_jw_t *w) { return w->err ? -1 : (int)w->len; }

static int pex_json_int(const char *js, const char *key, int64_t *out) {
    if (!js || !key) return 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ') p++;
    *out = strtoll(p, NULL, 10);
    return 1;
}
static int pex_json_bool(const char *js, const char *key, int *out) {
    if (!js || !key) return 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (strncmp(p, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 1; }
    return 0;
}

#define pex_snprintf snprintf
#define pex_log(...) do {} while (0)

#include "../usb_meter/pex_usb_abi.h"
#include "../usb_meter/meter_abi.h"

/* Mock host state */
static uint64_t m_km_now_us = 1000000ull;
static pex_usb_fn m_km_usb_cb = NULL;
static pex_task_fn m_km_tick_cb = NULL;
static pex_bus_op_fn m_km_diag_op = NULL;
static int m_km_usb_resets = 0;
static int m_km_auth_tx_count = 0;
static int m_km_start_graph_tx_count = 0;
static int m_km_enable_pd_tx_count = 0;
static uint8_t m_km_tx_order[64];
static int m_km_tx_order_n = 0;
static int m_km_fail_start_graph = 0;
static int m_km_fail_enable_pd = 0; /* >0: reject that many ENABLE_PD attempts (or <0: always reject) */
static int m_km_fail_auth = 0;
static uint8_t m_km_last_out_pkt[64];
static uint16_t m_km_last_out_len = 0;
static int m_km_send_adc_on_getdata = 0;
static uint16_t m_km_adc_seq = 0;
static meter_ctrl_fn m_km_ctrl_fn = NULL;
static void *m_km_ctrl_ctx = NULL;
static uint32_t m_km_reg_dev_id = 0;
static uint8_t m_km_coord_streaming = 0;
static uint8_t m_km_coord_pd_on = 0;
static int m_km_ingested_samples = 0;
static int m_km_ingested_pd_count = 0;
static meter_pd_event_t m_km_last_pd_ev;

static uint64_t pex_us(void) { return m_km_now_us; }
static int pex_has(uint32_t g) { (void)g; return 1; }
static void pex_ref(pex_mod_t *m) { (void)m; }
static void pex_unref(pex_mod_t *m) { (void)m; }
static int pex_sched_every(uint32_t ms, pex_task_fn fn, void *arg) {
    (void)ms; (void)arg; m_km_tick_cb = fn; return 1;
}
static void pex_sched_cancel(int id) { (void)id; m_km_tick_cb = NULL; }
static int pex_bus_op(const char *name, pex_bus_op_fn fn, void *arg) {
    (void)arg;
    if (strcmp(name, "km003c.diag") == 0) { m_km_diag_op = fn; }
    return PEX_OK;
}

static int mock_coord_dev_register(const meter_desc_t *desc, meter_ctrl_fn ctrl, void *ctrl_ctx) {
    (void)desc; m_km_ctrl_fn = ctrl; m_km_ctrl_ctx = ctrl_ctx; m_km_reg_dev_id = 1u; return 1;
}
static void mock_coord_dev_unregister(uint32_t id, uint8_t r) { (void)id; (void)r; m_km_reg_dev_id = 0; }
static int mock_coord_ingest_samples(uint32_t id, const meter_sample_t *s, size_t n) {
    (void)id; (void)s; m_km_ingested_samples += (int)n; return (int)n;
}
static int mock_coord_ingest_pd(uint32_t id, const meter_pd_event_t *e) {
    (void)id;
    if (e) { m_km_last_pd_ev = *e; }
    m_km_ingested_pd_count++;
    return 0;
}
static void mock_coord_heartbeat(uint32_t id) { (void)id; }
static void mock_coord_update_state(uint32_t id, uint8_t streaming, uint16_t sps,
                                    uint8_t pd_on, int64_t e, int64_t c) {
    (void)id; (void)sps; (void)e; (void)c;
    m_km_coord_streaming = streaming;
    m_km_coord_pd_on = pd_on;
}
static const meter_coord_vtable_t m_mock_coord_vt = {
    .version        = METER_ABI_VERSION,
    .dev_register   = mock_coord_dev_register,
    .dev_unregister = mock_coord_dev_unregister,
    .ingest_samples = mock_coord_ingest_samples,
    .ingest_pd      = mock_coord_ingest_pd,
    .heartbeat      = mock_coord_heartbeat,
    .update_state   = mock_coord_update_state,
};

static int m_dummy_mod_tok;
static pex_mod_t *pex_find(const char *name) {
    return strcmp(name, "usb_meter") == 0 ? (pex_mod_t *)&m_dummy_mod_tok : NULL;
}
static uint32_t pex_sym(pex_mod_t *m, const char *sym) {
    (void)m; return strcmp(sym, "meter_coord_api") == 0 ? 1u : 0u;
}
/* Note: on 64-bit host, km003c_app.c casts pex_call() through uint32_t, so we
 * provide a tiny #define override for coord_try_bind testing via KM_HOST_COORD_VT. */
static uint32_t pex_call(pex_mod_t *m, uint32_t sym, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    (void)m; (void)sym; (void)a; (void)b; (void)c; (void)d; return 0u;
}

typedef struct {
    int       active;
    uint32_t  handle;
    uint8_t   ep;
    uint16_t  len;
    uintptr_t tag;
} m_usb_req_t;
static m_usb_req_t m_usb_q[8];
static int m_usb_q_head = 0, m_usb_q_tail = 0;

int pex_usb_list(pex_usb_dev_info_t *out, size_t max_n) { (void)out; (void)max_n; return 0; }
int pex_usb_dev_info(uint32_t h, pex_usb_dev_info_t *out) {
    memset(out, 0, sizeof(*out));
    out->handle = h; out->vid = KM_VID; out->pid = KM_PID; out->num_itf = 3;
    return PEX_USB_OK;
}
int pex_usb_get_config_desc(uint32_t h, uint8_t *buf, size_t cap) {
    (void)h;
    static const uint8_t cfg[] = {
        9, 2, 32, 0, 1, 1, 0, 0x80, 100,
        9, 4, 0, 0, 2, 0xFF, 0, 0, 0,
        7, 5, 0x01, 2, 64, 0, 0,
        7, 5, 0x81, 2, 64, 0, 0,
    };
    if (cap < sizeof(cfg)) return PEX_USB_EINVAL;
    memcpy(buf, cfg, sizeof(cfg));
    return (int)sizeof(cfg);
}
int pex_usb_reset_device(uint32_t h) { (void)h; m_km_usb_resets++; return PEX_USB_OK; }
int pex_usb_claim_interface(uint32_t h, uint8_t itf) { (void)h; (void)itf; return PEX_USB_OK; }
int pex_usb_release_interface(uint32_t h, uint8_t itf) { (void)h; (void)itf; return PEX_USB_OK; }
int pex_usb_listen(uint16_t vid, uint16_t pid, pex_usb_fn fn, void *arg) {
    (void)vid; (void)pid; (void)arg; m_km_usb_cb = fn; return 1;
}
int pex_usb_unlisten(int id) { (void)id; m_km_usb_cb = NULL; return PEX_USB_OK; }
int pex_usb_control_xfer(uint32_t h, const pex_usb_setup_t *s, const uint8_t *o, uint32_t t, uintptr_t tag) {
    (void)h; (void)s; (void)o; (void)t; (void)tag; return PEX_USB_OK;
}
int pex_usb_get_string(uint32_t h, uint8_t idx, uint16_t l, uintptr_t tag) {
    (void)h; (void)idx; (void)l; (void)tag; return PEX_USB_OK;
}
int pex_usb_cancel(uint32_t h, uint8_t ep, uintptr_t tag) {
    (void)h; (void)ep; (void)tag; return 0;
}
int pex_usb_xfer(uint32_t h, uint8_t ep, uint8_t *buf, uint16_t len, uint32_t tmo, uintptr_t tag) {
    (void)tmo;
    if ((ep & 0x80u) == 0 && buf && len > 0) {
        size_t cl = len < sizeof(m_km_last_out_pkt) ? len : sizeof(m_km_last_out_pkt);
        memcpy(m_km_last_out_pkt, buf, cl);
        m_km_last_out_len = (uint16_t)cl;
        uint8_t ptype = buf[0] & 0x7Fu;
        if (m_km_tx_order_n < 64) { m_km_tx_order[m_km_tx_order_n++] = ptype; }
        if (ptype == KM_PKT_STREAMING_AUTH) { m_km_auth_tx_count++; }
        if (ptype == KM_PKT_START_GRAPH)    { m_km_start_graph_tx_count++; }
        if (ptype == KM_PKT_ENABLE_PD)      { m_km_enable_pd_tx_count++; }
    }
    m_usb_req_t *r = &m_usb_q[m_usb_q_tail % 8];
    r->active = 1; r->handle = h; r->ep = ep; r->len = len; r->tag = tag;
    m_usb_q_tail++;
    return PEX_USB_OK;
}

/* Stubs for km003c_dfu.c and km003c_trigger.c hooks */
#include "km003c_internal.h"
void km003c_dfu_init(void) {}
void km003c_dfu_deinit(void) {}
void km003c_dfu_on_attach(km003c_dev_t *d) { (void)d; }
void km003c_dfu_on_detach(km003c_dev_t *d) { (void)d; }
void km003c_dfu_on_xfer_done(km003c_dev_t *d, uint8_t k, int8_t st, const uint8_t *data, uint32_t len) {
    (void)d; (void)k; (void)st; (void)data; (void)len;
}
void km003c_dfu_tick(uint64_t now_us) { (void)now_us; }
int  km003c_dfu_is_busy(void) { return 0; }
int  km003c_dfu_is_active_for(const km003c_dev_t *d) { (void)d; return 0; }
int  km003c_dfu_jump_settling(uint64_t now_us) { (void)now_us; return 0; }
int  km003c_dfu_cmd_start(km003c_dev_t *d, const char *p, char *o, size_t c) { (void)d; (void)p; (void)o; (void)c; return -1; }
int  km003c_dfu_cmd_status(char *o, size_t c) { (void)o; (void)c; return 0; }
int  km003c_dfu_cmd_boot_app(km003c_dev_t *d, const char *p, char *o, size_t c) { (void)d; (void)p; (void)o; (void)c; return -1; }
void km003c_trigger_reset(km003c_dev_t *d) { (void)d; }
int  km003c_trigger_cmd_pdtest(km003c_dev_t *d, const char *p, char *o, size_t c) { (void)d; (void)p; (void)o; (void)c; return -1; }
int  km003c_trigger_cmd_qctest(km003c_dev_t *d, const char *p, char *o, size_t c) { (void)d; (void)p; (void)o; (void)c; return -1; }
void km003c_trigger_on_usb_event(km003c_dev_t *d, const pex_usb_event_t *ev, const uint8_t *data) { (void)d; (void)ev; (void)data; }
void km003c_trigger_tick(km003c_dev_t *d, uint64_t now_us) { (void)d; (void)now_us; }

#include "km003c_app.c"

static void pump_mock_usb_once(void) {
    if (m_usb_q_head == m_usb_q_tail) { return; }
    m_usb_req_t req = m_usb_q[m_usb_q_head % 8];
    m_usb_q_head++;
    pex_usb_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind = PEX_USB_EV_XFER_DONE;
    ev.ep_addr = req.ep;
    ev.dev_handle = req.handle;
    ev.tag = req.tag;
    ev.timestamp_us = m_km_now_us;

    if ((req.ep & 0x80u) == 0) {
        ev.status = PEX_USB_OK;
        ev.actual_len = req.len;
        m_km_usb_cb(&ev, NULL, NULL);
        return;
    }

    /* Bulk IN response based on last Bulk OUT command */
    uint8_t ptype = m_km_last_out_pkt[0] & 0x7Fu;
    uint8_t tid   = m_km_last_out_pkt[1];
    uint8_t resp[128];
    memset(resp, 0, sizeof(resp));

    if (s_devs[0].txn_kind == KM_TXN_DRAIN) {
        ev.status = PEX_USB_ETIMEDOUT;
        m_km_usb_cb(&ev, NULL, NULL);
        return;
    }

    if (ptype == KM_PKT_STREAMING_AUTH) {
        if (m_km_fail_auth) {
            ev.status = PEX_USB_ETIMEDOUT;
            m_km_usb_cb(&ev, NULL, NULL);
            return;
        }
        resp[0] = KM_PKT_STREAMING_AUTH;
        resp[1] = 0u;
        resp[2] = 0x05u; /* ok=1, level=2 */
        resp[3] = 0x02u;
        ev.status = PEX_USB_OK;
        ev.actual_len = 36u;
        m_km_usb_cb(&ev, resp, NULL);
        return;
    }

    if (ptype == KM_PKT_START_GRAPH) {
        if (m_km_fail_start_graph) {
            resp[0] = KM_PKT_REJECTED;
            resp[1] = tid;
            ev.status = PEX_USB_OK;
            ev.actual_len = 4u;
            m_km_usb_cb(&ev, resp, NULL);
            return;
        }
        resp[0] = KM_PKT_ACCEPT;
        resp[1] = tid;
        ev.status = PEX_USB_OK;
        ev.actual_len = 4u;
        m_km_usb_cb(&ev, resp, NULL);
        return;
    }

    if (ptype == KM_PKT_ENABLE_PD) {
        uint8_t pt_u = 0, tid_u = 0;
        uint16_t attr_u = 0;
        int res_u = 0;
        km_ctrl_unpack(m_km_last_out_pkt, &pt_u, &tid_u, &attr_u, &res_u);
        if (attr_u != 1u || m_km_fail_enable_pd != 0) {
            if (attr_u == 1u && m_km_fail_enable_pd > 0) { m_km_fail_enable_pd--; }
            resp[0] = KM_PKT_REJECTED;
            resp[1] = tid;
            ev.status = PEX_USB_OK;
            ev.actual_len = 4u;
            m_km_usb_cb(&ev, resp, NULL);
            return;
        }
        resp[0] = KM_PKT_ACCEPT;
        resp[1] = tid;
        ev.status = PEX_USB_OK;
        ev.actual_len = 4u;
        m_km_usb_cb(&ev, resp, NULL);
        return;
    }

    if (ptype == KM_PKT_GET_DATA && m_km_send_adc_on_getdata) {
        /* Build PUTDATA with 1 ADCQUEUE sample (20 B) -> 4 (hdr) + 4 (ext) + 20 = 28 B */
        uint32_t words = 6u; /* 24 B = 6 words */
        km_put_u32le(resp + 0, (uint32_t)KM_PKT_PUTDATA | ((uint32_t)tid << 8) | (words << 22));
        km_put_u32le(resp + 4, (uint32_t)KM_ATTR_ADCQUEUE | (20u << 22));
        km_put_u16le(resp + 8, m_km_adc_seq++);
        km_put_u32le(resp + 12, 5000000u);
        km_put_u32le(resp + 16, 100000u);
        ev.status = PEX_USB_OK;
        ev.actual_len = 28u;
        m_km_usb_cb(&ev, resp, NULL);
        return;
    }

    /* Default: ACCEPT */
    resp[0] = KM_PKT_ACCEPT;
    resp[1] = tid;
    ev.status = PEX_USB_OK;
    ev.actual_len = 4u;
    m_km_usb_cb(&ev, resp, NULL);
}

static void pump_km_machine(int steps, uint64_t dt_us) {
    for (int i = 0; i < steps; i++) {
        m_km_now_us += dt_us;
        if (m_km_tick_cb) { m_km_tick_cb(NULL); }
        int guard = 0;
        while (m_usb_q_head != m_usb_q_tail && guard++ < 16) {
            pump_mock_usb_once();
        }
    }
}

static void setup_ready_km003c(void) {
    m_km_now_us = 1000000ull;
    m_km_usb_resets = 0;
    m_km_auth_tx_count = 0;
    m_km_start_graph_tx_count = 0;
    m_km_enable_pd_tx_count = 0;
    m_km_tx_order_n = 0;
    m_km_fail_start_graph = 0;
    m_km_fail_enable_pd = 0;
    m_km_fail_auth = 0;
    m_km_send_adc_on_getdata = 0;
    m_km_adc_seq = 0;
    m_km_coord_streaming = 0;
    m_km_coord_pd_on = 0;
    m_km_ingested_samples = 0;
    m_km_ingested_pd_count = 0;
    memset(&m_km_last_pd_ev, 0, sizeof(m_km_last_pd_ev));
    m_usb_q_head = m_usb_q_tail = 0;

    pex_main(NULL, PEX_INIT, NULL);
    s_coord_vt = &m_mock_coord_vt;
    pex_main(NULL, PEX_APP_RUN, NULL);

    /* Attach handle 0x0101 directly into KM_ST_READY with valid HWID + initial auth */
    pex_usb_event_t att;
    memset(&att, 0, sizeof(att));
    att.kind = PEX_USB_EV_ATTACH;
    att.dev_handle = 0x0101u;
    m_km_usb_cb(&att, NULL, NULL);

    km003c_dev_t *d = &s_devs[0];
    d->st = KM_ST_READY;
    d->txn_kind = KM_TXN_NONE;
    d->txn_phase = KM_PH_IDLE;
    d->have_hwid = 1;
    memset(d->hwid, 0x42, sizeof(d->hwid));
    d->auth_level = 2;
    d->last_auth_us = m_km_now_us;
    d->last_valid_reply_us = m_km_now_us;
    d->last_keepalive_us = m_km_now_us;
    km003c_copy_str(d->serial, sizeof(d->serial), "022862");
    km003c_copy_str(d->model, sizeof(d->model), "KM003C");
    km003c_copy_str(d->fw, sizeof(d->fw), "1.8.9");
    dev_register_coord(d);
    m_usb_q_head = m_usb_q_tail = 0;
    m_km_tx_order_n = 0;
    m_km_auth_tx_count = 0;
    m_km_start_graph_tx_count = 0;
    m_km_enable_pd_tx_count = 0;
}

static void test_stale_auth_reauth_before_start(void) {
    setup_ready_km003c();
    km003c_dev_t *d = &s_devs[0];

    /* Simulate 70 seconds idle (> 60 s KM_AUTH_STALE_US) with periodic keepalive */
    m_km_now_us += 70000000ull;
    d->last_valid_reply_us = m_km_now_us;
    d->last_keepalive_us = m_km_now_us;

    char reply[128];
    CHECK(meter_ctrl_dispatch(d, 1u, METER_CMD_START, 10u, "{}", reply, sizeof(reply)) > 0);
    pump_km_machine(10, 5000ull);

    CHECK(d->streaming == 1);
    CHECK(m_km_auth_tx_count == 1);
    CHECK(m_km_start_graph_tx_count == 1);
    /* Verify STREAMING_AUTH was sent BEFORE START_GRAPH! */
    int idx_auth = -1, idx_start = -1;
    for (int i = 0; i < m_km_tx_order_n; i++) {
        if (m_km_tx_order[i] == KM_PKT_STREAMING_AUTH && idx_auth < 0) { idx_auth = i; }
        if (m_km_tx_order[i] == KM_PKT_START_GRAPH && idx_start < 0)   { idx_start = i; }
    }
    CHECK(idx_auth >= 0 && idx_start > idx_auth);
    CHECK(d->last_auth_us > 1000000ull);

    pex_main(NULL, PEX_APP_STOP, NULL);
}

static void test_want_streaming_retry_reset_and_diag(void) {
    setup_ready_km003c();
    km003c_dev_t *d = &s_devs[0];

    /* Reject START_GRAPH -> KM_OP_START fails all internal retries, must NOT abandon want_streaming */
    m_km_fail_start_graph = 1;
    char reply[128];
    CHECK(meter_ctrl_dispatch(d, 1u, METER_CMD_START, 10u, "{}", reply, sizeof(reply)) > 0);

    /* Cycle 1: fails after retries -> start_failures == 1, want_streaming stays 1, 2 s backoff */
    pump_km_machine(100, 5000ull); /* +500 ms */
    CHECK(d->want_streaming == 1);
    CHECK(d->streaming == 0);
    CHECK(d->start_failures == 1);
    CHECK(d->start_retry_until_us > m_km_now_us);
    CHECK(m_km_usb_resets == 0);

    /* Advance past 2 s backoff -> Cycle 2 fails -> start_failures == 2, 5 s backoff */
    d->last_valid_reply_us = m_km_now_us + 2100000ull;
    m_km_now_us += 2100000ull;
    pump_km_machine(100, 5000ull);
    CHECK(d->want_streaming == 1);
    CHECK(d->streaming == 0);
    CHECK(d->start_failures == 2);
    CHECK(m_km_usb_resets == 0);

    /* Advance past 5 s backoff -> Cycle 3 fails -> triggers USB reset! */
    d->last_valid_reply_us = m_km_now_us + 5100000ull;
    m_km_now_us += 5100000ull;
    pump_km_machine(100, 5000ull);
    CHECK(d->want_streaming == 1);
    CHECK(m_km_usb_resets == 1);
    CHECK(d->diag.usb_resets == 1);
    CHECK(d->diag.pkt_rejected > 0);

    /* Now device recovers and streams real ADC samples -> start_failures resets to 0 */
    m_km_fail_start_graph = 0;
    m_km_send_adc_on_getdata = 1;
    d->start_failures = 2; /* verify arrival of real ADC clears this */
    d->start_retry_until_us = m_km_now_us;
    d->last_valid_reply_us = m_km_now_us;
    pump_km_machine(40, 25000ull);
    CHECK(d->streaming == 1);
    CHECK(d->diag.adc_batches >= 1);
    CHECK(d->diag.adc_samples >= 1);
    CHECK(d->start_failures == 0);
    CHECK(m_km_ingested_samples >= 1);

    /* Verify km003c.diag JSON output */
    CHECK(m_km_diag_op != NULL);
    char diag_buf[2048];
    int n = m_km_diag_op(NULL, "{}", diag_buf, sizeof(diag_buf));
    CHECK(n > 100);
    CHECK(strstr(diag_buf, "\"serial\":\"022862\"") != NULL);
    CHECK(strstr(diag_buf, "\"st\":\"ready\"") != NULL);
    CHECK(strstr(diag_buf, "\"want_streaming\":true") != NULL);
    CHECK(strstr(diag_buf, "\"streaming\":true") != NULL);
    CHECK(strstr(diag_buf, "\"want_pd\":true") != NULL);
    CHECK(strstr(diag_buf, "\"pd_on\":true") != NULL);
    CHECK(strstr(diag_buf, "\"pd_ok\":") != NULL);
    CHECK(strstr(diag_buf, "\"pd_err\":") != NULL);
    CHECK(strstr(diag_buf, "\"pd_events\":") != NULL);
    CHECK(strstr(diag_buf, "\"usb_resets\":1") != NULL);
    CHECK(strstr(diag_buf, "\"adc_batches\":") != NULL);
    CHECK(strstr(diag_buf, "\"events\":[") != NULL);
    CHECK(strstr(diag_buf, "\"USB_RESET\"") != NULL);

    pex_main(NULL, PEX_APP_STOP, NULL);
}

static void test_always_on_pd_auth_retry_cc_pin_and_diag(void) {
    setup_ready_km003c();
    km003c_dev_t *d = &s_devs[0];

    /* 1. Always-on PD: handle_attach sets want_pd=1; stale auth must re-auth BEFORE ENABLE_PD */
    CHECK(d->want_pd == 1);
    CHECK(d->pd_on == 0);
    m_km_now_us += 70000000ull; /* >60s stale auth */
    d->last_valid_reply_us = m_km_now_us;
    d->last_keepalive_us = m_km_now_us;
    pump_km_machine(10, 5000ull);
    CHECK(d->pd_on == 1);
    CHECK(m_km_coord_pd_on == 1);
    CHECK(d->diag.pd_ok == 1);
    CHECK(m_km_auth_tx_count == 1);
    CHECK(m_km_enable_pd_tx_count == 1);
    int idx_auth = -1, idx_pd = -1;
    for (int i = 0; i < m_km_tx_order_n; i++) {
        if (m_km_tx_order[i] == KM_PKT_STREAMING_AUTH && idx_auth < 0) { idx_auth = i; }
        if (m_km_tx_order[i] == KM_PKT_ENABLE_PD && idx_pd < 0)        { idx_pd = i; }
    }
    CHECK(idx_auth >= 0 && idx_pd > idx_auth);

    /* 2. KM_OP_START clears pd_on on STOP_GRAPH and re-enables PD after START_GRAPH;
     *    if ENABLE_PD is rejected once, it re-auths and retries ENABLE_PD! */
    m_km_tx_order_n = 0;
    m_km_auth_tx_count = 0;
    m_km_enable_pd_tx_count = 0;
    m_km_fail_enable_pd = 1; /* reject first ENABLE_PD -> triggers re-auth + retry */
    char reply[128];
    CHECK(meter_ctrl_dispatch(d, 1u, METER_CMD_START, 10u, "{}", reply, sizeof(reply)) > 0);
    pump_km_machine(20, 5000ull);
    CHECK(d->streaming == 1);
    CHECK(d->want_pd == 1);
    CHECK(d->pd_on == 1);
    CHECK(m_km_enable_pd_tx_count == 2);
    CHECK(m_km_auth_tx_count == 1); /* re-auth triggered by KM_PKT_REJECTED */
    CHECK(d->diag.pd_ok == 2);

    /* 3. Persistent ENABLE_PD rejection backs off (2s -> 5s) and reconciles on recovery */
    CHECK(meter_ctrl_dispatch(d, 1u, METER_CMD_STOP, 0u, "{}", reply, sizeof(reply)) > 0);
    m_km_fail_enable_pd = -1; /* always reject */
    pump_km_machine(20, 5000ull);
    CHECK(d->streaming == 0);
    CHECK(d->want_pd == 1); /* preserved across STOP */
    CHECK(d->pd_on == 0);
    CHECK(d->diag.pd_err == 1);
    CHECK(d->pd_retry_until_us > m_km_now_us);
    /* Advance past 2 s backoff -> recovers when device stops rejecting */
    m_km_fail_enable_pd = 0;
    m_km_now_us += 2100000ull;
    d->last_valid_reply_us = m_km_now_us;
    d->last_keepalive_us = m_km_now_us;
    pump_km_machine(10, 5000ull);
    CHECK(d->pd_on == 1);
    CHECK(d->diag.pd_ok == 3);

    /* 4. on_pd_record_cb populates cc_pin from (rec->ev >> 4) for non-message events */
    km_pd_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.t_us = m_km_now_us;
    rec.dev_ms = 123u;
    rec.kind = KM_PD_CONNECT;
    rec.ev = (uint8_t)((2u << 4) | KM_PD_EV_ATTACH); /* CC2 attach */
    on_pd_record_cb(d, &rec);
    CHECK(m_km_ingested_pd_count == 1);
    CHECK(m_km_last_pd_ev.kind == METER_PD_EV_ATTACH);
    CHECK(m_km_last_pd_ev.cc_pin == 2u);
    CHECK(d->diag.pd_events == 1u);

    const uint8_t gcrc[2] = { 0x41u, 0x00u };
    memset(&rec, 0, sizeof(rec));
    rec.t_us = m_km_now_us + 1000ull;
    rec.dev_ms = 124u;
    rec.kind = KM_PD_MSG;
    rec.sop = 0u;
    rec.ev = 0x20u; /* ignored for KM_PD_MSG */
    rec.data = gcrc;
    rec.data_len = 2u;
    on_pd_record_cb(d, &rec);
    CHECK(m_km_ingested_pd_count == 2);
    CHECK(m_km_last_pd_ev.kind == METER_PD_EV_MSG);
    CHECK(m_km_last_pd_ev.cc_pin == 0u);
    CHECK(d->diag.pd_events == 2u);

    /* 5. km003c.diag reflects PD counters */
    char diag_buf[2048];
    int dn = m_km_diag_op(NULL, "{}", diag_buf, sizeof(diag_buf));
    CHECK(dn > 100);
    CHECK(strstr(diag_buf, "\"want_pd\":true") != NULL);
    CHECK(strstr(diag_buf, "\"pd_on\":true") != NULL);
    CHECK(strstr(diag_buf, "\"pd_ok\":3") != NULL);
    CHECK(strstr(diag_buf, "\"pd_err\":1") != NULL);
    CHECK(strstr(diag_buf, "\"pd_events\":2") != NULL);

    pex_main(NULL, PEX_APP_STOP, NULL);
}

int main(void) {
    RUN_TEST(test_ctrl_pack_unpack);
    RUN_TEST(test_pkt_parse_chained_ext_and_flags);
    RUN_TEST(test_pkt_parse_logmetadata_whole_rest);
    RUN_TEST(test_build_set_data_and_dfu_pkts);
    RUN_TEST(test_aes128_fips197_and_km_keys);
    RUN_TEST(test_crc32_vectors);
    RUN_TEST(test_memory_read_confirm_and_decrypt);
    RUN_TEST(test_streaming_auth_and_info_parsers);
    RUN_TEST(test_adcqueue_and_energy);
    RUN_TEST(test_pd_streaming_parser);
    RUN_TEST(test_offline_dir_and_samples);
    RUN_TEST(test_zlp_boundary_handling);
    RUN_TEST(test_mencrypt_parser_and_hw_compat);
    RUN_TEST(test_protocol_trigger_parsers);
    RUN_TEST(test_stale_auth_reauth_before_start);
    RUN_TEST(test_want_streaming_retry_reset_and_diag);
    RUN_TEST(test_always_on_pd_auth_retry_cc_pin_and_diag);

    printf("\nKM003C host tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
