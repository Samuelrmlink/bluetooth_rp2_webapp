#include "pex.h"
#include "rl78_proto.h"
#include <string.h>

static void delay_ms(uint32_t ms) {
    uint32_t t0 = pex_ms();
    while ((uint32_t)(pex_ms() - t0) < ms) {}
}

uint8_t rl78_frame_checksum(uint8_t len_byte, const uint8_t *payload, size_t n) {
    uint8_t sum = len_byte;
    for (size_t i = 0; i < n; i++) {
        sum = (uint8_t)(sum + payload[i]);
    }
    return (uint8_t)(0u - sum);
}

uint16_t rl78_data_checksum16(const uint8_t *data, size_t len) {
    uint16_t sum = 0u;
    for (size_t i = 0; i < len; i++) {
        sum = (uint16_t)(sum + data[i]);
    }
    return (uint16_t)(0u - sum);
}

const char *rl78_status_str(uint8_t st) {
    switch (st) {
    case RL78_ST_ACK:         return "ack";
    case RL78_ST_ERR_COMMAND: return "unsupported_command";
    case RL78_ST_ERR_PARAM:   return "parameter_error";
    case RL78_ST_ERR_PROTECT: return "security_protected";
    case RL78_ST_NACK:        return "checksum_nack";
    case RL78_ST_ERR_ERASE:   return "erase_error";
    case RL78_ST_ERR_BLANK:   return "not_blank";
    case RL78_ST_ERR_VERIFY:  return "verify_mismatch";
    case RL78_ST_ERR_WRITE:   return "write_error";
    default:                  return "status_error";
    }
}

static int send_cmd_frame(rl78_ctx_t *ctx, uint8_t cmd, const uint8_t *params, size_t plen) {
    if (!ctx || !ctx->phy || plen > 254u) { return PEX_EINVAL; }
    uint8_t frame[264];
    uint8_t len_byte = (uint8_t)((1u + plen) & 0xFFu);
    frame[0] = RL78_SOH;
    frame[1] = len_byte;
    frame[2] = cmd;
    if (plen > 0u) {
        memcpy(&frame[3], params, plen);
    }
    frame[3u + plen] = rl78_frame_checksum(len_byte, &frame[2], 1u + plen);
    frame[4u + plen] = RL78_ETX;
    ctx->phy->rx_flush();
    return ctx->phy->tx(frame, 5u + plen);
}

static int send_data_frame(rl78_ctx_t *ctx, const uint8_t *data, size_t len, int is_last) {
    if (!ctx || !ctx->phy || len == 0u || len > RL78_MAX_FRAME_DATA) { return PEX_EINVAL; }
    uint8_t frame[262];
    uint8_t len_byte = (uint8_t)(len & 0xFFu); /* 0x00 encodes 256 */
    frame[0] = RL78_STX;
    frame[1] = len_byte;
    memcpy(&frame[2], data, len);
    frame[2u + len] = rl78_frame_checksum(len_byte, data, len);
    frame[3u + len] = is_last ? RL78_ETX : RL78_ETB;
    ctx->phy->rx_flush();
    return ctx->phy->tx(frame, 4u + len);
}

static int recv_stx_frame(rl78_ctx_t *ctx, uint8_t *out, size_t cap, size_t *out_len,
                          uint8_t *term_out, uint32_t timeout_ms) {
    if (!ctx || !ctx->phy || !out) { return PEX_EINVAL; }
    uint8_t hdr[2];
    int r = ctx->phy->rx(&hdr[0], 1u, timeout_ms);
    if (r != 1) { return PEX_EAGAIN; }
    if (hdr[0] != RL78_STX) { return PEX_EIO; }

    r = ctx->phy->rx(&hdr[1], 1u, timeout_ms);
    if (r != 1) { return PEX_EAGAIN; }
    size_t dlen = hdr[1] ? (size_t)hdr[1] : 256u;
    if (dlen > cap) { return PEX_ENOSPC; }

    /* Read payload + SUM + ETX/ETB */
    r = ctx->phy->rx(out, dlen, timeout_ms);
    if (r != (int)dlen) { return PEX_EAGAIN; }

    uint8_t tail[2];
    r = ctx->phy->rx(tail, 2u, timeout_ms);
    if (r != 2) { return PEX_EAGAIN; }

    uint8_t expect_sum = rl78_frame_checksum(hdr[1], out, dlen);
    if (tail[0] != expect_sum) { return PEX_ECRC; }
    if (tail[1] != RL78_ETX && tail[1] != RL78_ETB) { return PEX_EIO; }

    if (out_len)  { *out_len = dlen; }
    if (term_out) { *term_out = tail[1]; }
    return PEX_OK;
}

static int recv_status(rl78_ctx_t *ctx, uint8_t *extra, size_t extra_cap, size_t *extra_len,
                       uint32_t timeout_ms) {
    uint8_t buf[16];
    size_t n = 0;
    int rc = recv_stx_frame(ctx, buf, sizeof buf, &n, NULL, timeout_ms);
    if (rc < 0) { return rc; }
    if (n < 1u) { return PEX_EIO; }
    ctx->last_st1 = buf[0];
    ctx->last_st2 = (n >= 2u) ? buf[1] : RL78_ST_ACK;
    if (extra && extra_cap > 0u) {
        size_t copy = n > extra_cap ? extra_cap : n;
        memcpy(extra, buf, copy);
    }
    if (extra_len) { *extra_len = n; }
    return (buf[0] == RL78_ST_ACK) ? PEX_OK : PEX_EIO;
}

static uint8_t baud_to_code(uint32_t baud, uint32_t *actual_out) {
    if (baud >= 750000u) { *actual_out = 1000000u; return 0x03u; }
    if (baud >= 375000u) { *actual_out = 500000u;  return 0x02u; }
    if (baud >= 180000u) { *actual_out = 250000u;  return 0x01u; }
    *actual_out = 115200u;
    return 0x00u;
}

static void put_u24_le(uint8_t *dst, uint32_t v) {
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
}

static uint32_t get_u24_le(const uint8_t *src) {
    return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16);
}

int rl78_connect(rl78_ctx_t *ctx, const rl78_phy_ops_t *phy,
                 const rl78_phy_cfg_t *cfg, uint16_t vdd_mv) {
    if (!ctx || !phy || !cfg) { return PEX_EINVAL; }
    memset(ctx, 0, sizeof *ctx);
    ctx->phy = phy;
    ctx->cfg = *cfg;
    if (vdd_mv < 1800u || vdd_mv > 5500u) { vdd_mv = 3300u; }
    ctx->vdd_mv = vdd_mv;

    uint32_t target_baud = 115200u;
    uint8_t baud_code = baud_to_code(cfg->baud ? cfg->baud : 115200u, &target_baud);
    uint8_t vdd_code = (uint8_t)((vdd_mv + 50u) / 100u); /* 100 mV units, e.g. 33 = 3.3V */

    /* 1. Hardware entry sequence (RESET + TOOL0) & PIO UART at 115200 bps */
    int rc = phy->enter_mode(cfg);
    if (rc < 0) { return rc; }

    /* 2. Send 0x3A (select 1-wire UART mode) at 115200 bps */
    uint8_t mode_byte = RL78_MODE_1WIRE;
    rc = phy->tx(&mode_byte, 1u);
    if (rc < 0) { phy->deinit(); return rc; }
    delay_ms(2u);

    /* 3. Baud Rate Set (0x9A): [baud_code, vdd_100mV] at 115200 bps */
    uint8_t br_params[2] = { baud_code, vdd_code };
    rc = send_cmd_frame(ctx, RL78_CMD_BAUD_RATE_SET, br_params, 2u);
    if (rc < 0) { phy->deinit(); return rc; }

    uint8_t br_st[8];
    size_t br_len = 0;
    rc = recv_status(ctx, br_st, sizeof br_st, &br_len, 250u);
    if (rc < 0) { phy->deinit(); return rc; }
    if (br_len >= 3u) {
        ctx->mode_freq_mhz = br_st[2];
    }

    /* 4. Switch host PIO baud rate if faster speed negotiated */
    if (target_baud != 115200u) {
        rc = phy->set_baud(target_baud);
        if (rc < 0) { phy->deinit(); return rc; }
        delay_ms(2u);
    }
    ctx->cfg.baud = target_baud;

    /* 5. Reset command (0x00) at active baud rate to verify synchronization */
    ctx->connected = 1u;
    rc = rl78_cmd_reset(ctx);
    if (rc < 0) {
        ctx->connected = 0u;
        phy->deinit();
        return rc;
    }

    /* 6. Silicon Signature (0xC0) to discover exact device & flash bounds */
    rc = rl78_cmd_signature(ctx, &ctx->sig);
    if (rc < 0) {
        ctx->connected = 0u;
        phy->deinit();
        return rc;
    }
    return PEX_OK;
}

void rl78_disconnect(rl78_ctx_t *ctx) {
    if (!ctx) { return; }
    if (ctx->phy && ctx->phy->deinit) {
        ctx->phy->deinit();
    }
    ctx->connected = 0u;
}

int rl78_reset_run(rl78_ctx_t *ctx) {
    if (!ctx || !ctx->phy || !ctx->phy->reset_run) { return PEX_ESTATE; }
    ctx->connected = 0u;
    return ctx->phy->reset_run(&ctx->cfg);
}

int rl78_cmd_reset(rl78_ctx_t *ctx) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    int rc = send_cmd_frame(ctx, RL78_CMD_RESET, NULL, 0u);
    if (rc < 0) { return rc; }
    return recv_status(ctx, NULL, 0u, NULL, 250u);
}

int rl78_cmd_signature(rl78_ctx_t *ctx, rl78_signature_t *out) {
    if (!ctx || !ctx->connected || !out) { return PEX_EINVAL; }
    int rc = send_cmd_frame(ctx, RL78_CMD_SIGNATURE, NULL, 0u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 250u);
    if (rc < 0) { return rc; }

    uint8_t data[32];
    size_t n = 0;
    rc = recv_stx_frame(ctx, data, sizeof data, &n, NULL, 250u);
    if (rc < 0) { return rc; }
    if (n < 22u) { return PEX_EIO; }

    memset(out, 0, sizeof *out);
    memcpy(out->device_code, &data[0], 3u);
    memcpy(out->device_name, &data[3], 10u);
    out->device_name[10] = 0;
    /* Trim trailing spaces */
    for (int i = 9; i >= 0 && out->device_name[i] == ' '; i--) {
        out->device_name[i] = 0;
    }
    out->code_flash_end  = get_u24_le(&data[13]);
    out->code_flash_size = out->code_flash_end + 1u;
    out->data_flash_end  = get_u24_le(&data[16]);
    if (out->data_flash_end >= RL78_DATA_FLASH_BASE) {
        out->data_flash_size = (out->data_flash_end - RL78_DATA_FLASH_BASE) + 1u;
    }
    memcpy(out->fw_ver, &data[19], 3u);
    ctx->sig = *out;
    return PEX_OK;
}

int rl78_cmd_block_erase(rl78_ctx_t *ctx, uint32_t addr) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    uint8_t p[3];
    put_u24_le(p, addr & ~((uint32_t)RL78_BLOCK_SIZE - 1u));
    int rc = send_cmd_frame(ctx, RL78_CMD_BLOCK_ERASE, p, 3u);
    if (rc < 0) { return rc; }
    return recv_status(ctx, NULL, 0u, NULL, 600u);
}

int rl78_cmd_blank_check(rl78_ctx_t *ctx, uint32_t start_addr, uint32_t end_addr, int *is_blank_out) {
    if (!ctx || !ctx->connected || end_addr < start_addr) { return PEX_EINVAL; }
    uint8_t p[7];
    put_u24_le(&p[0], start_addr);
    put_u24_le(&p[3], end_addr);
    p[6] = 0x00u; /* D00: normal blank check */
    int rc = send_cmd_frame(ctx, RL78_CMD_BLANK_CHECK, p, 7u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 500u);
    if (rc == PEX_OK) {
        if (is_blank_out) { *is_blank_out = 1; }
        return PEX_OK;
    }
    if (ctx->last_st1 == RL78_ST_ERR_BLANK) {
        if (is_blank_out) { *is_blank_out = 0; }
        return PEX_OK;
    }
    return rc;
}

int rl78_cmd_program(rl78_ctx_t *ctx, uint32_t start_addr, const uint8_t *data, uint32_t len) {
    if (!ctx || !ctx->connected || !data || len == 0u) { return PEX_EINVAL; }
    /* RL78 Protocol A requires 256-byte page alignment (EA[7:0] = 0xFF);
     * pad any trailing partial page with 0xFF (erased flash value). */
    uint32_t padded_len = (len + (RL78_MAX_FRAME_DATA - 1u)) & ~(uint32_t)(RL78_MAX_FRAME_DATA - 1u);
    uint32_t end_addr = start_addr + padded_len - 1u;
    uint8_t p[6];
    put_u24_le(&p[0], start_addr);
    put_u24_le(&p[3], end_addr);
    int rc = send_cmd_frame(ctx, RL78_CMD_PROGRAMMING, p, 6u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 250u);
    if (rc < 0) { return rc; }

    uint8_t pad[RL78_MAX_FRAME_DATA];
    uint32_t off = 0u;
    while (off < padded_len) {
        uint32_t avail = (off < len) ? (len - off) : 0u;
        const uint8_t *frame = data + off;
        if (avail < RL78_MAX_FRAME_DATA) {
            if (avail > 0u) { memcpy(pad, data + off, avail); }
            memset(pad + avail, 0xFFu, RL78_MAX_FRAME_DATA - avail);
            frame = pad;
        }
        int is_last = (off + RL78_MAX_FRAME_DATA >= padded_len);
        rc = send_data_frame(ctx, frame, RL78_MAX_FRAME_DATA, is_last);
        if (rc < 0) { return rc; }

        /* Target returns [ST1, ST2] after each data frame */
        uint8_t st[4];
        size_t stn = 0;
        rc = recv_status(ctx, st, sizeof st, &stn, 600u);
        if (rc < 0) { return rc; }
        if (stn >= 2u && st[1] != RL78_ST_ACK) {
            ctx->last_st2 = st[1];
            return PEX_EIO;
        }
        off += RL78_MAX_FRAME_DATA;
    }

    /* Final completion status frame after ETX data block */
    return recv_status(ctx, NULL, 0u, NULL, 600u);
}

int rl78_cmd_verify(rl78_ctx_t *ctx, uint32_t start_addr, const uint8_t *data, uint32_t len) {
    if (!ctx || !ctx->connected || !data || len == 0u) { return PEX_EINVAL; }
    uint32_t padded_len = (len + (RL78_MAX_FRAME_DATA - 1u)) & ~(uint32_t)(RL78_MAX_FRAME_DATA - 1u);
    uint32_t end_addr = start_addr + padded_len - 1u;
    uint8_t p[6];
    put_u24_le(&p[0], start_addr);
    put_u24_le(&p[3], end_addr);
    int rc = send_cmd_frame(ctx, RL78_CMD_VERIFY, p, 6u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 250u);
    if (rc < 0) { return rc; }

    uint8_t pad[RL78_MAX_FRAME_DATA];
    uint32_t off = 0u;
    while (off < padded_len) {
        uint32_t avail = (off < len) ? (len - off) : 0u;
        const uint8_t *frame = data + off;
        if (avail < RL78_MAX_FRAME_DATA) {
            if (avail > 0u) { memcpy(pad, data + off, avail); }
            memset(pad + avail, 0xFFu, RL78_MAX_FRAME_DATA - avail);
            frame = pad;
        }
        int is_last = (off + RL78_MAX_FRAME_DATA >= padded_len);
        rc = send_data_frame(ctx, frame, RL78_MAX_FRAME_DATA, is_last);
        if (rc < 0) { return rc; }

        uint8_t st[4];
        size_t stn = 0;
        rc = recv_status(ctx, st, sizeof st, &stn, 500u);
        if (rc < 0) { return rc; }
        if (stn >= 2u && st[1] != RL78_ST_ACK) {
            ctx->last_st2 = st[1];
            return (st[1] == RL78_ST_ERR_VERIFY) ? PEX_ECRC : PEX_EIO;
        }
        off += RL78_MAX_FRAME_DATA;
    }
    return PEX_OK;
}

int rl78_cmd_checksum(rl78_ctx_t *ctx, uint32_t start_addr, uint32_t end_addr, uint16_t *cs_out) {
    if (!ctx || !ctx->connected || end_addr < start_addr || !cs_out) { return PEX_EINVAL; }
    uint8_t p[6];
    put_u24_le(&p[0], start_addr);
    put_u24_le(&p[3], end_addr);
    int rc = send_cmd_frame(ctx, RL78_CMD_CHECKSUM, p, 6u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 500u);
    if (rc < 0) { return rc; }

    uint8_t data[8];
    size_t n = 0;
    rc = recv_stx_frame(ctx, data, sizeof data, &n, NULL, 500u);
    if (rc < 0) { return rc; }
    if (n < 2u) { return PEX_EIO; }
    *cs_out = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    return PEX_OK;
}

int rl78_cmd_security_get(rl78_ctx_t *ctx, rl78_security_t *out) {
    if (!ctx || !ctx->connected || !out) { return PEX_EINVAL; }
    int rc = send_cmd_frame(ctx, RL78_CMD_SECURITY_GET, NULL, 0u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 250u);
    if (rc < 0) { return rc; }

    uint8_t data[16];
    size_t n = 0;
    rc = recv_stx_frame(ctx, data, sizeof data, &n, NULL, 250u);
    if (rc < 0) { return rc; }
    if (n < 8u) { return PEX_EIO; }

    memset(out, 0, sizeof *out);
    memcpy(out->raw, data, 8u);
    out->flags        = data[0];
    out->boot_cluster = data[1];
    out->shield_start = (uint16_t)data[2] | ((uint16_t)data[3] << 8);
    out->shield_end   = (uint16_t)data[4] | ((uint16_t)data[5] << 8);
    return PEX_OK;
}

int rl78_cmd_security_set(rl78_ctx_t *ctx, const uint8_t sec8[8]) {
    if (!ctx || !ctx->connected || !sec8) { return PEX_EINVAL; }
    int rc = send_cmd_frame(ctx, RL78_CMD_SECURITY_SET, NULL, 0u);
    if (rc < 0) { return rc; }
    rc = recv_status(ctx, NULL, 0u, NULL, 250u);
    if (rc < 0) { return rc; }

    rc = send_data_frame(ctx, sec8, 8u, 1);
    if (rc < 0) { return rc; }
    return recv_status(ctx, NULL, 0u, NULL, 500u);
}
