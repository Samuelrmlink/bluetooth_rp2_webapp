/*
 * Standalone host C unit tests for km001_wire.c (framing, sum8, CRC-16/MODBUS,
 * serial obfuscation decode, sub=0 / sub=1 sample parsing, RMW config write
 * preserving calibration, 5-group stats, offline 13-sample chunks + integrator,
 * 24-byte FUSB302B register dump, and QCTEST 0xB150..0xB153 commands).
 *
 * Build & run:
 *   cc -Wall -Wextra -Werror -Ipex/modules/drivers/km001 \
 *      pex/modules/drivers/km001/km001_wire.c \
 *      pex/modules/drivers/km001/host_test_km001.c -o /tmp/test_km001 && /tmp/test_km001
 */
#include "km001_wire.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void test_crc16_modbus(void) {
    const uint8_t check[] = "123456789";
    assert(km001_crc16(check, 9u) == 0x4B37u);
    printf("PASS test_crc16_modbus (0x4B37)\n");
}

static void test_framing_and_checksum(void) {
    uint8_t pkt[KM001_PKT_LEN];
    size_t n = km001_build_handshake(2u, pkt);
    assert(n == 7u);
    assert(pkt[0] == KM001_SYNC_OUT);
    assert(pkt[1] == 3u);
    assert(pkt[2] == KM001_TYPE_HANDSHAKE);
    assert(pkt[3] == 2u);
    assert(km001_verify_checksum(pkt, KM001_PKT_LEN));

    /* Corrupt payload -> checksum must fail */
    pkt[3] ^= 1u;
    assert(!km001_verify_checksum(pkt, KM001_PKT_LEN));

    /* Measurement read 0x22 0x0B05 0x00 */
    n = km001_build_read(KM001_ID_MEASURE, 0u, pkt);
    assert(n == 9u);
    assert(pkt[0] == 0x55u && pkt[1] == 5u && pkt[2] == 0x22u);
    assert(pkt[3] == 0x05u && pkt[4] == 0x0Bu && pkt[5] == 0x00u);
    assert(km001_verify_checksum(pkt, KM001_PKT_LEN));
    /* Zero padding verified */
    for (size_t i = n; i < KM001_PKT_LEN; i++) { assert(pkt[i] == 0u); }
    printf("PASS test_framing_and_checksum\n");
}

static void test_serial_decode(void) {
    /* Encode known ASCII "XX816450" backwards through inverse transform:
     * forward: v = ((w ^ 0x3FBA7961) + 0x9ABF2C65) ^ 0x41CAB548
     * inverse: w = (((v ^ 0x41CAB548) - 0x9ABF2C65) ^ 0x3FBA7961) */
    const uint8_t plain[8] = { 'X', 'X', '8', '1', '6', '4', '5', '0' };
    uint8_t raw[8];
    for (int w = 0; w < 2; w++) {
        uint32_t v = (uint32_t)plain[w * 4] | ((uint32_t)plain[w * 4 + 1] << 8) |
                     ((uint32_t)plain[w * 4 + 2] << 16) | ((uint32_t)plain[w * 4 + 3] << 24);
        uint32_t inv = ((v ^ 0x41CAB548u) - 0x9ABF2C65u) ^ 0x3FBA7961u;
        wr_u32(&raw[w * 4], inv);
    }
    char dec[13], clean[16];
    km001_decode_serial(raw, dec);
    assert(strcmp(dec, "XX816450XXXX") == 0);
    km001_clean_serial(dec, clean, sizeof(clean));
    assert(strcmp(clean, "816450") == 0);

    /* Non-ASCII byte (< '0' or > 'Z') clamps to 'X' */
    const uint8_t bad[8] = { 0x01, 'A', 'B', 'C', '1', '2', '3', 0x7F };
    for (int w = 0; w < 2; w++) {
        uint32_t v = (uint32_t)bad[w * 4] | ((uint32_t)bad[w * 4 + 1] << 8) |
                     ((uint32_t)bad[w * 4 + 2] << 16) | ((uint32_t)bad[w * 4 + 3] << 24);
        uint32_t inv = ((v ^ 0x41CAB548u) - 0x9ABF2C65u) ^ 0x3FBA7961u;
        wr_u32(&raw[w * 4], inv);
    }
    km001_decode_serial(raw, dec);
    assert(strcmp(dec, "XABC123XXXXX") == 0);
    km001_clean_serial(dec, clean, sizeof(clean));
    assert(strcmp(clean, "ABC123") == 0);
    printf("PASS test_serial_decode\n");
}

static void test_measure_parsing(void) {
    /* 1. sub=1 10 Hz stream frame */
    uint8_t s1[KM001_PKT_LEN] = {0};
    s1[0] = KM001_SYNC_IN;
    s1[1] = 0x25u;
    s1[2] = KM001_TYPE_READ | 0x40u;
    wr_u16(&s1[3], KM001_ID_MEASURE);
    s1[5] = KM001_SUB_STREAM;
    wr_u32(&s1[0x06], (uint32_t)5126800);   /* 5.1268 V */
    wr_u32(&s1[0x0A], (uint32_t)-196800);   /* -196.8 mA (signed negative!) */
    wr_u32(&s1[0x0E], (uint32_t)1008954);   /* ~1.009 W */
    wr_u32(&s1[0x12], (uint32_t)1170);      /* D+ 1.170 V */
    wr_u32(&s1[0x16], (uint32_t)1165);      /* D- 1.165 V */
    wr_u16(&s1[0x22], (uint16_t)(int16_t)314); /* 31.4 C */
    s1[0x24] = 0x05u;

    km001_measure_t m;
    assert(km001_parse_measure(s1, sizeof(s1), &m) == 0);
    assert(m.sub == KM001_SUB_STREAM);
    assert(m.vbus_uv == 5126800);
    assert(m.ibus_ua == -196800);
    assert(m.pwr_uw == 1008954);
    assert(m.dp_mv == 1170);
    assert(m.dm_mv == 1165);
    assert(m.temp_0p1c == 314);
    assert(m.status == 0x05u);
    assert(!m.has_counters);

    /* 2. sub=0 live block with counters and recording flag */
    uint8_t s0[KM001_PKT_LEN] = {0};
    s0[0] = KM001_SYNC_IN;
    s0[1] = 0x3Du;
    s0[2] = KM001_TYPE_READ | 0x40u;
    wr_u16(&s0[3], KM001_ID_MEASURE);
    s0[5] = KM001_SUB_LIVE;
    wr_u32(&s0[0x06], 123u);          /* mah_int */
    wr_u32(&s0[0x0A], 615u);          /* mwh_int */
    wr_u32(&s0[0x0E], 600u);          /* 60.0 s */
    wr_u32(&s0[0x12], 0xAC7C00E9u);   /* high junk + 233 points */
    wr_u32(&s0[0x16], 1800u);         /* 0.5 mAh remainder */
    wr_u32(&s0[0x1A], 3600u);         /* 1.0 mWh remainder */
    wr_u32(&s0[0x1E], 12000000u);     /* 12.0 V */
    wr_u32(&s0[0x22], 1500000u);      /* 1.5 A */
    wr_u32(&s0[0x26], 18000000u);     /* 18.0 W */
    wr_u32(&s0[0x2A], 3300u);
    wr_u32(&s0[0x2E], 600u);
    wr_u16(&s0[0x3A], (uint16_t)(int16_t)-25); /* -2.5 C */
    s0[0x3C] = 2u; /* rate_idx */
    s0[0x3D] = 1u; /* recording = true */

    assert(km001_parse_measure(s0, sizeof(s0), &m) == 0);
    assert(m.sub == KM001_SUB_LIVE);
    assert(m.vbus_uv == 12000000);
    assert(m.ibus_ua == 1500000);
    assert(m.temp_0p1c == -25);
    assert(m.has_counters && m.recording && m.rate_idx == 2u);
    assert(m.live_counters.valid);
    assert(km001_stat_points(&m.live_counters) == 233u);
    assert(km001_stat_charge_uah(&m.live_counters) == 123500);
    assert(km001_stat_energy_uwh(&m.live_counters) == 616000);
    printf("PASS test_measure_parsing\n");
}

static void test_config_rmw_preserves_calibration(void) {
    uint8_t page0[KM001_PKT_LEN] = {0};
    page0[0] = KM001_SYNC_IN;
    page0[1] = 0x3Bu;
    page0[2] = KM001_TYPE_READ | 0x40u;
    wr_u16(&page0[3], KM001_ID_CONFIG);
    page0[5] = KM001_CFG_PAGE_MAIN;
    page0[0x0A] = 2u;                 /* active_group */
    wr_u16(&page0[0x0C], 50u);        /* autorun_ma */
    wr_u16(&page0[0x0E], 20u);        /* autostop_ma */
    wr_u16(&page0[0x10], 6u);         /* 60 min */
    wr_u16(&page0[0x12], 36u);        /* 3.6 s */
    page0[0x15] = KM001_CFG_AUTORUN;
    /* Calibration constants calA (0x16..0x19), calB (0x1A..0x1D), calC (0x1E..0x21) */
    uint8_t calA[4] = { 0x11, 0x22, 0x33, 0x44 };
    uint8_t calB[4] = { 0x55, 0x66, 0x77, 0x88 };
    uint8_t calC[4] = { 0x99, 0xAA, 0xBB, 0xCC };
    memcpy(&page0[0x16], calA, 4u);
    memcpy(&page0[0x1A], calB, 4u);
    memcpy(&page0[0x1E], calC, 4u);
    page0[0x22] = 1u;                 /* speed = MEDIUM */
    page0[0x23] = 0xD1u; page0[0x24] = 0xD2u; page0[0x25] = 0xD3u;
    page0[0x26] = 0xD4u; page0[0x27] = 0xD5u;

    km001_config_t cur;
    assert(km001_parse_config(page0, sizeof(page0), &cur) == 0);
    assert(cur.active_group == 2u && cur.autorun_ma == 50u && cur.interval_0p1s == 36u && cur.speed == 1u);

    km001_config_t want = cur;
    want.interval_0p1s = 72u; /* 7.2 s */
    want.speed = 3u;          /* EXTREME */
    uint8_t wr_pkt[KM001_PKT_LEN];
    size_t wn = km001_build_config_write(page0, sizeof(page0), &want,
                                         KM001_SET_INTERVAL | KM001_SET_SPEED, wr_pkt);
    assert(wn == KM001_PKT_LEN);
    assert(wr_pkt[0] == KM001_SYNC_OUT && wr_pkt[1] == 0x3Fu && wr_pkt[2] == KM001_TYPE_WRITE);
    /* Modified fields */
    assert(wr_pkt[0x12] == 72u && wr_pkt[0x13] == 0u);
    assert(wr_pkt[0x26] == 3u);
    /* Unmodified fields */
    assert(wr_pkt[0x0A] == 2u);
    assert(wr_pkt[0x0C] == 50u);
    /* Calibration constants MUST be echoed verbatim (calA twice at 0x16 and 0x1A!) */
    assert(memcmp(&wr_pkt[0x16], calA, 4u) == 0);
    assert(memcmp(&wr_pkt[0x1A], calA, 4u) == 0);
    assert(memcmp(&wr_pkt[0x1E], calB, 4u) == 0);
    assert(memcmp(&wr_pkt[0x22], calC, 4u) == 0);
    assert(wr_pkt[0x27] == 0xD1u && wr_pkt[0x2B] == 0xD5u);
    printf("PASS test_config_rmw_preserves_calibration\n");
}

static void test_offline_groups_and_chunks(void) {
    assert(km001_offline_chunks(13u) == 1u);
    assert(km001_offline_last_chunk(13u) == 13u);
    assert(km001_offline_chunks(14u) == 2u);
    assert(km001_offline_last_chunk(14u) == 1u);
    assert(km001_offline_chunks(233u) == 18u);
    assert(km001_offline_last_chunk(233u) == 12u);

    uint8_t req[KM001_PKT_LEN];
    size_t rn = km001_build_offline_req(2u, 17u, req);
    assert(rn == 16u);
    assert(km001_verify_checksum(req, KM001_PKT_LEN));
    assert(req[5] == KM001_SUB_OFFLINE && req[6] == 2u && req[7] == 17u && req[8] == 0u);

    /* Group stats page 4 (groups 0 and 1, with group 1 invalid >= 100000 mAh) */
    uint8_t pg4[KM001_PKT_LEN] = {0};
    pg4[0] = KM001_SYNC_IN; pg4[1] = 0x36u; pg4[2] = KM001_TYPE_READ | 0x40u;
    wr_u16(&pg4[3], KM001_ID_CONFIG); pg4[5] = KM001_CFG_PAGE_GROUPS01;
    wr_u32(&pg4[6], 500u);      /* group 0 valid */
    wr_u32(&pg4[18], 100u);     /* 100 points */
    wr_u32(&pg4[0x1E], 100000u);/* group 1 invalid sentinel */
    km001_group_stat_t gs[2];
    uint8_t first = 99u;
    assert(km001_parse_group_stats(pg4, sizeof(pg4), KM001_CFG_PAGE_GROUPS01, gs, &first) == 2);
    assert(first == 0u && gs[0].valid && km001_stat_points(&gs[0]) == 100u && !gs[1].valid);

    /* Decode 13 offline samples at 3600 ms interval: 5000 mV, 1000 mA each -> 1 mAh, 5 mWh per sample */
    uint8_t chk[KM001_PKT_LEN] = {0};
    chk[0] = KM001_SYNC_IN; chk[1] = 0x3Au; chk[2] = KM001_TYPE_READ | 0x40u;
    wr_u16(&chk[3], KM001_ID_MEASURE); chk[5] = KM001_SUB_OFFLINE;
    for (int i = 0; i < 13; i++) {
        wr_u16(&chk[6 + i * 4], (uint16_t)(int16_t)5000);
        wr_u16(&chk[6 + i * 4 + 2], (uint16_t)(int16_t)1000);
    }
    km001_integrator_t acc = {0, 0};
    km001_offline_sample_t out[13];
    assert(km001_decode_offline_chunk(chk, sizeof(chk), 13, 3600u, &acc, out) == 13);
    assert(out[0].vbus_uv == 5000000 && out[0].ibus_ua == 1000000);
    assert(out[0].charge_uah == 1000 && out[0].energy_uwh == 5000);
    assert(out[12].charge_uah == 13000 && out[12].energy_uwh == 65000);
    printf("PASS test_offline_groups_and_chunks\n");
}

static void test_regs_and_qctest(void) {
    /* FUSB302B register dump + address map */
    assert(km001_regs_addr(0) == 0x01u);
    assert(km001_regs_addr(15) == 0x10u);
    assert(km001_regs_addr(16) == 0x3Cu);
    assert(km001_regs_addr(22) == 0x42u);
    assert(km001_regs_addr(23) == 0x43u);
    assert(km001_regs_addr(24) == 0x00u);

    uint8_t rrep[KM001_PKT_LEN] = {0};
    rrep[0] = KM001_SYNC_IN; rrep[1] = 0x20u; rrep[2] = KM001_TYPE_READ | 0x40u;
    wr_u16(&rrep[3], KM001_ID_MEASURE); rrep[5] = KM001_SUB_REGS;
    for (uint8_t i = 0; i < KM001_REGS_COUNT; i++) { rrep[6 + i] = (uint8_t)(0xA0u + i); }
    uint8_t regs[KM001_REGS_COUNT];
    assert(km001_parse_regs(rrep, sizeof(rrep), regs, sizeof(regs)) == (int)KM001_REGS_COUNT);
    assert(regs[0] == 0xA0u && regs[23] == (uint8_t)(0xA0u + 23u));

    /* QCTEST 0x31 0xB150..0xB153 command builders */
    uint8_t pkt[KM001_PKT_LEN];
    uint16_t cid = 0u;
    uint8_t sub = 0u;

    assert(km001_build_qctest(KM001_QC_OP_SELECT, KM001_QC_PROTO_QC3, pkt, &cid, &sub) == 10u);
    assert(cid == KM001_CMD_QC_SELECT && sub == 1u && pkt[6] == KM001_QC_PROTO_QC3);
    assert(km001_verify_checksum(pkt, KM001_PKT_LEN));

    assert(km001_build_qctest(KM001_QC_OP_SELECT, 99u, pkt, &cid, &sub) == 0u); /* invalid proto */

    assert(km001_build_qctest(KM001_QC_OP_POLLSEL, 0u, pkt, &cid, &sub) == 10u);
    assert(cid == KM001_CMD_QC_SELECT && sub == 3u && km001_verify_checksum(pkt, KM001_PKT_LEN));

    assert(km001_build_qctest(KM001_QC_OP_TRIGGER, 1u, pkt, &cid, &sub) == 10u);
    assert(cid == KM001_CMD_QC_TRIGGER && sub == 1u && km001_verify_checksum(pkt, KM001_PKT_LEN));

    assert(km001_build_qctest(KM001_QC_OP_VOLT, 9000u, pkt, &cid, &sub) == 11u);
    assert(cid == KM001_CMD_QC_TRIGGER && sub == 1u && pkt[6] == (9000u & 0xFFu) && pkt[7] == (9000u >> 8));
    assert(km001_verify_checksum(pkt, KM001_PKT_LEN));

    assert(km001_build_qctest(KM001_QC_OP_POLL, 0u, pkt, &cid, &sub) == 10u);
    assert(cid == KM001_CMD_QC_TRIGGER && sub == 3u && km001_verify_checksum(pkt, KM001_PKT_LEN));

    assert(km001_build_qctest(KM001_QC_OP_AUTO, 0u, pkt, &cid, &sub) == 10u);
    assert(cid == KM001_CMD_QC_AUTO && sub == 1u && km001_verify_checksum(pkt, KM001_PKT_LEN));

    assert(km001_build_qctest(KM001_QC_OP_EXIT, 0u, pkt, &cid, &sub) == 10u);
    assert(cid == KM001_CMD_QC_EXIT && sub == 1u && km001_verify_checksum(pkt, KM001_PKT_LEN));

    printf("PASS test_regs_and_qctest\n");
}

int main(void) {
    test_crc16_modbus();
    test_framing_and_checksum();
    test_serial_decode();
    test_measure_parsing();
    test_config_rmw_preserves_calibration();
    test_offline_groups_and_chunks();
    test_regs_and_qctest();
    printf("ALL km001 host tests PASSED!\n");
    return 0;
}
