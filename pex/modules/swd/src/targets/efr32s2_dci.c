#include "pex.h"
#include "targets/efr32s2_dci.h"
#include <string.h>

typedef struct {
    uint8_t  ap_sel;
    uint32_t csw_base;
    uint32_t csw_cur;
} dci_ap_save_t;

static int dci_enter(adiv5_ctx_t *dap, dci_ap_save_t *sv) {
    sv->ap_sel   = dap->ap_sel;
    sv->csw_base = dap->csw_base;
    sv->csw_cur  = dap->csw_cur;

    dap->ap_sel       = EFR32_DCI_APSEL;
    dap->csw_base     = EFR32_DCI_CSW & ~(ADIV5_CSW_SIZE_MASK | ADIV5_CSW_ADDRINC_MASK);
    dap->csw_cur      = 0xFFFFFFFFu;
    dap->select_cache = 0xFFFFFFFFu;

    int rc = adiv5_ap_write(dap, EFR32_DCI_APSEL, ADIV5_AP_CSW, EFR32_DCI_CSW);
    if (rc == PEX_OK) {
        dap->csw_cur = EFR32_DCI_CSW;
    }
    return rc;
}

static void dci_leave(adiv5_ctx_t *dap, const dci_ap_save_t *sv) {
    dap->ap_sel       = sv->ap_sel;
    dap->csw_base     = sv->csw_base;
    dap->csw_cur      = 0xFFFFFFFFu;
    dap->select_cache = 0xFFFFFFFFu;
}

static int dci_reg_rd(adiv5_ctx_t *dap, uint32_t reg, uint32_t *out) {
    int rc = adiv5_ap_write(dap, EFR32_DCI_APSEL, ADIV5_AP_TAR, reg);
    if (rc < 0) { return rc; }
    return adiv5_ap_read(dap, EFR32_DCI_APSEL, ADIV5_AP_DRW, out);
}

static int dci_reg_wr(adiv5_ctx_t *dap, uint32_t reg, uint32_t val) {
    int rc = adiv5_ap_write(dap, EFR32_DCI_APSEL, ADIV5_AP_TAR, reg);
    if (rc < 0) { return rc; }
    return adiv5_ap_write(dap, EFR32_DCI_APSEL, ADIV5_AP_DRW, val);
}

static int dci_wait_status(adiv5_ctx_t *dap, uint32_t mask, uint32_t expect, uint32_t timeout_ms) {
    uint32_t t0 = pex_ms();
    for (uint32_t i = 0; i < 400000u; i++) {
        uint32_t st = 0;
        int rc = dci_reg_rd(dap, EFR32_DCI_STATUS, &st);
        if (rc < 0) { return rc; }
        if ((st & mask) == expect) { return PEX_OK; }
        if ((uint32_t)(pex_ms() - t0) >= timeout_ms) { return PEX_EAGAIN; }
    }
    return PEX_EAGAIN;
}

static uint32_t rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t xor_words(const uint32_t *w, uint32_t n) {
    uint32_t acc = 0u;
    for (uint32_t i = 0; i < n; i++) { acc ^= w[i]; }
    return acc;
}

int efr32_dci_xfer(adiv5_ctx_t *dap, const uint32_t *tx_words, uint32_t tx_nwords,
                   uint32_t *rx_words, uint32_t rx_max_words, uint32_t *rx_nwords_out,
                   uint16_t *se_status_out, uint32_t timeout_ms) {
    if (!dap || !tx_words || tx_nwords < 2u) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }
    if (se_status_out) { *se_status_out = 0xFFFFu; }
    if (rx_nwords_out) { *rx_nwords_out = 0u; }

    dci_ap_save_t sv;
    int rc = dci_enter(dap, &sv);
    if (rc < 0) {
        dci_leave(dap, &sv);
        return rc;
    }

    /* Drain any stale response word left in DCI_RDATA before issuing a new command */
    for (int d = 0; d < 32; d++) {
        uint32_t st = 0;
        if (dci_reg_rd(dap, EFR32_DCI_STATUS, &st) < 0) { break; }
        if (!(st & EFR32_DCI_STATUS_RDATAVALID)) { break; }
        uint32_t junk = 0;
        dci_reg_rd(dap, EFR32_DCI_RDATA, &junk);
    }

    for (uint32_t i = 0; i < tx_nwords; i++) {
        rc = dci_wait_status(dap, EFR32_DCI_STATUS_WPENDING, 0u, timeout_ms);
        if (rc < 0) { goto out; }
        rc = dci_reg_wr(dap, EFR32_DCI_WDATA, tx_words[i]);
        if (rc < 0) { goto out; }
    }

    rc = dci_wait_status(dap, EFR32_DCI_STATUS_RDATAVALID, EFR32_DCI_STATUS_RDATAVALID, timeout_ms);
    if (rc < 0) { goto out; }

    uint32_t hdr = 0;
    rc = dci_reg_rd(dap, EFR32_DCI_RDATA, &hdr);
    if (rc < 0) { goto out; }

    uint16_t se_st = (uint16_t)((hdr >> 16) & 0xFFFFu);
    uint32_t total_bytes = hdr & 0xFFFFu;
    if (se_status_out) { *se_status_out = se_st; }

    if (total_bytes < 4u || (total_bytes & 3u) != 0u || total_bytes > 512u) {
        rc = PEX_EIO;
        goto out;
    }
    uint32_t payload_words = (total_bytes - 4u) / 4u;
    uint32_t stored = 0u;
    for (uint32_t i = 0; i < payload_words; i++) {
        rc = dci_wait_status(dap, EFR32_DCI_STATUS_RDATAVALID, EFR32_DCI_STATUS_RDATAVALID, timeout_ms);
        if (rc < 0) { goto out; }
        uint32_t w = 0;
        rc = dci_reg_rd(dap, EFR32_DCI_RDATA, &w);
        if (rc < 0) { goto out; }
        if (rx_words && stored < rx_max_words) {
            rx_words[stored++] = w;
        }
    }
    if (rx_nwords_out) { *rx_nwords_out = stored; }
    rc = (se_st == EFR32_DCI_RESP_OK) ? PEX_OK : PEX_EIO;

out:
    dci_leave(dap, &sv);
    return rc;
}

int efr32_dci_read_se_status(adiv5_ctx_t *dap, uint32_t words_out[9], uint32_t *nwords_out,
                             uint16_t *se_status_out) {
    if (!words_out) { return PEX_EINVAL; }
    memset(words_out, 0, 9u * sizeof(uint32_t));
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_READ_SE_STATUS };
    uint32_t n = 0;
    int rc = efr32_dci_xfer(dap, tx, 2u, words_out, 9u, &n, se_status_out, 500u);
    if (nwords_out) { *nwords_out = n; }
    return rc;
}

int efr32_dci_read_se_serial(adiv5_ctx_t *dap, uint8_t serial_out[16], uint16_t *se_status_out) {
    if (!serial_out) { return PEX_EINVAL; }
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_READ_SE_SERIAL };
    uint32_t rx[4] = { 0, 0, 0, 0 };
    uint32_t n = 0;
    int rc = efr32_dci_xfer(dap, tx, 2u, rx, 4u, &n, se_status_out, 500u);
    if (rc < 0) { return rc; }
    if (n < 4u) { return PEX_EIO; }
    for (uint32_t i = 0; i < 4u; i++) { wr32_le(serial_out + i * 4u, rx[i]); }
    return PEX_OK;
}

int efr32_dci_read_otp_config(adiv5_ctx_t *dap, uint32_t cfg_out[6], uint16_t *se_status_out) {
    if (!cfg_out) { return PEX_EINVAL; }
    memset(cfg_out, 0, 6u * sizeof(uint32_t));
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_READ_OTP_CONFIG };
    uint32_t n = 0;
    int rc = efr32_dci_xfer(dap, tx, 2u, cfg_out, 6u, &n, se_status_out, 500u);
    if (rc < 0) { return rc; }
    return (n >= 6u) ? PEX_OK : PEX_EIO;
}

int efr32_dci_read_pubkey(adiv5_ctx_t *dap, uint8_t slot, uint8_t key_out[64],
                          uint16_t *se_status_out) {
    if (!key_out) { return PEX_EINVAL; }
    uint32_t cmd;
    if (slot == EFR32_DCI_SLOT_SIGN) { cmd = EFR32_DCI_CMD_READ_SIGN_PUBKEY; }
    else if (slot == EFR32_DCI_SLOT_COMMAND) { cmd = EFR32_DCI_CMD_READ_CMD_PUBKEY; }
    else { return PEX_EINVAL; }

    uint32_t tx[2] = { 8u, cmd };
    uint32_t rx[16];
    uint32_t n = 0;
    int rc = efr32_dci_xfer(dap, tx, 2u, rx, 16u, &n, se_status_out, 500u);
    if (rc < 0) { return rc; }
    if (n < 16u) { return PEX_EIO; }
    for (uint32_t i = 0; i < 16u; i++) { wr32_le(key_out + i * 4u, rx[i]); }
    return PEX_OK;
}

int efr32_dci_write_pubkey(adiv5_ctx_t *dap, uint8_t slot, const uint8_t key64[64],
                           int verify, uint16_t *se_status_out) {
    if (!key64) { return PEX_EINVAL; }
    uint32_t cmd;
    if (slot == EFR32_DCI_SLOT_SIGN) { cmd = EFR32_DCI_CMD_WRITE_SIGN_PUBKEY; }
    else if (slot == EFR32_DCI_SLOT_COMMAND) { cmd = EFR32_DCI_CMD_WRITE_CMD_PUBKEY; }
    else { return PEX_EINVAL; }

    /* Wire format: [0x4C (76B), cmd, XOR(key_words[0..15]), key_words[0..15]] */
    uint32_t tx[19];
    tx[0] = 76u;
    tx[1] = cmd;
    for (uint32_t i = 0; i < 16u; i++) {
        tx[3u + i] = rd32_le(key64 + i * 4u);
    }
    tx[2] = xor_words(&tx[3], 16u);

    int rc = efr32_dci_xfer(dap, tx, 19u, NULL, 0u, NULL, se_status_out, 1500u);
    if (rc < 0) { return rc; }

    if (verify) {
        uint8_t rb[64];
        rc = efr32_dci_read_pubkey(dap, slot, rb, se_status_out);
        if (rc < 0) { return rc; }
        if (memcmp(rb, key64, 64u) != 0) { return PEX_ECRC; }
    }
    return PEX_OK;
}

int efr32_dci_write_aes128(adiv5_ctx_t *dap, const uint8_t key16[16], uint16_t *se_status_out) {
    if (!key16) { return PEX_EINVAL; }
    /* Wire format: [0x1C (28B), 0xFF0B0501, XOR(key_words[0..3]), key_words[0..3]] */
    uint32_t tx[7];
    tx[0] = 28u;
    tx[1] = EFR32_DCI_CMD_WRITE_AES128_KEY;
    for (uint32_t i = 0; i < 4u; i++) {
        tx[3u + i] = rd32_le(key16 + i * 4u);
    }
    tx[2] = xor_words(&tx[3], 4u);
    return efr32_dci_xfer(dap, tx, 7u, NULL, 0u, NULL, se_status_out, 1500u);
}

int efr32_dci_write_otp_config(adiv5_ctx_t *dap, const uint32_t cfg[6], int verify,
                               uint16_t *se_status_out) {
    if (!cfg) { return PEX_EINVAL; }
    /* Wire format: [0x28 (40B), 0xFF000001, XOR(cfg[0..5]), 0x00000018 (24B), cfg[0..5]] */
    uint32_t tx[10];
    tx[0] = 40u;
    tx[1] = EFR32_DCI_CMD_WRITE_OTP_CONFIG;
    tx[2] = xor_words(cfg, 6u);
    tx[3] = 24u;
    for (uint32_t i = 0; i < 6u; i++) {
        tx[4u + i] = cfg[i];
    }
    int rc = efr32_dci_xfer(dap, tx, 10u, NULL, 0u, NULL, se_status_out, 1500u);
    if (rc < 0) { return rc; }

    if (verify) {
        uint32_t rb[6];
        rc = efr32_dci_read_otp_config(dap, rb, se_status_out);
        if (rc < 0) { return rc; }
        if (memcmp(rb, cfg, 6u * sizeof(uint32_t)) != 0) { return PEX_ECRC; }
    }
    return PEX_OK;
}

int efr32_dci_get_challenge(adiv5_ctx_t *dap, uint8_t challenge_out[16], uint16_t *se_status_out) {
    if (!challenge_out) { return PEX_EINVAL; }
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_GET_CHALLENGE };
    uint32_t rx[4] = { 0, 0, 0, 0 };
    uint32_t n = 0;
    int rc = efr32_dci_xfer(dap, tx, 2u, rx, 4u, &n, se_status_out, 1000u);
    if (rc < 0) { return rc; }
    if (n < 4u) { return PEX_EIO; }
    for (uint32_t i = 0; i < 4u; i++) { wr32_le(challenge_out + i * 4u, rx[i]); }
    return PEX_OK;
}

int efr32_dci_roll_challenge(adiv5_ctx_t *dap, uint8_t challenge_out[16], uint16_t *se_status_out) {
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_ROLL_CHALLENGE };
    uint32_t rx[4] = { 0, 0, 0, 0 };
    uint32_t n = 0;
    int rc = efr32_dci_xfer(dap, tx, 2u, rx, 4u, &n, se_status_out, 1500u);
    if (rc < 0) { return rc; }
    if (challenge_out) {
        if (n < 4u) { return PEX_EIO; }
        for (uint32_t i = 0; i < 4u; i++) { wr32_le(challenge_out + i * 4u, rx[i]); }
    }
    return PEX_OK;
}

int efr32_dci_open_debug(adiv5_ctx_t *dap, uint32_t unlock_bits,
                         const uint8_t *token, uint32_t token_len, uint16_t *se_status_out) {
    if (!token || token_len == 0u || (token_len & 3u) != 0u || token_len > 256u) {
        return PEX_EINVAL;
    }
    uint32_t bits = unlock_bits ? (unlock_bits | (1u << 1)) : EFR32_DCI_DEBUG_UNLOCK_ALL;
    uint32_t payload_words = token_len / 4u;
    uint32_t tx_nwords = 3u + payload_words;
    uint32_t tx[67];
    tx[0] = tx_nwords * 4u;
    tx[1] = EFR32_DCI_CMD_OPEN_DEBUG;
    tx[2] = bits;
    for (uint32_t i = 0; i < payload_words; i++) {
        tx[3u + i] = rd32_le(token + i * 4u);
    }
    int rc = efr32_dci_xfer(dap, tx, tx_nwords, NULL, 0u, NULL, se_status_out, 2500u);
    memset(tx, 0, tx_nwords * sizeof(uint32_t));
    return rc;
}

int efr32_dci_lock_debug(adiv5_ctx_t *dap, uint16_t *se_status_out) {
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_LOCK_DEBUG };
    return efr32_dci_xfer(dap, tx, 2u, NULL, 0u, NULL, se_status_out, 1500u);
}

int efr32_dci_enable_secure_debug(adiv5_ctx_t *dap, uint16_t *se_status_out) {
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_ENABLE_SECURE_DEBUG };
    return efr32_dci_xfer(dap, tx, 2u, NULL, 0u, NULL, se_status_out, 1500u);
}

int efr32_dci_disable_secure_debug(adiv5_ctx_t *dap, uint16_t *se_status_out) {
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_DISABLE_SECURE_DEBUG };
    return efr32_dci_xfer(dap, tx, 2u, NULL, 0u, NULL, se_status_out, 1500u);
}

int efr32_dci_disable_device_erase(adiv5_ctx_t *dap, uint16_t *se_status_out) {
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_DISABLE_DEVICE_ERASE };
    return efr32_dci_xfer(dap, tx, 2u, NULL, 0u, NULL, se_status_out, 1500u);
}

int efr32_dci_erase_device(adiv5_ctx_t *dap, uint16_t *se_status_out) {
    uint32_t tx[2] = { 8u, EFR32_DCI_CMD_ERASE_DEVICE };
    return efr32_dci_xfer(dap, tx, 2u, NULL, 0u, NULL, se_status_out, 3000u);
}
