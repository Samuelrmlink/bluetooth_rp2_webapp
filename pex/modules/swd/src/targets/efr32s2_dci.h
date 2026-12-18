#ifndef SWD_EFR32S2_DCI_H
#define SWD_EFR32S2_DCI_H

#include <stdint.h>
#include "adiv5.h"

/* Silicon Labs Series 2 Debug Challenge Interface (DCI) behind ADIv5 AP #1 (AN1303) */
#define EFR32_DCI_APSEL                 1u
#define EFR32_DCI_CSW                   0x22000002u /* 32-bit, no addr-inc */
#define EFR32_DCI_WDATA                 0x00001000u
#define EFR32_DCI_RDATA                 0x00001004u
#define EFR32_DCI_STATUS                0x00001008u
#define EFR32_DCI_STATUS_WPENDING       (1u << 0)
#define EFR32_DCI_STATUS_RDATAVALID     (1u << 8)

/* Verified Series 2 HSE DCI command opcodes (sli_se_manager_mailbox.h / AN1303) */
#define EFR32_DCI_CMD_READ_SE_SERIAL       0xFE000000u
#define EFR32_DCI_CMD_READ_SE_STATUS       0xFE010000u
#define EFR32_DCI_CMD_READ_OTP_CONFIG      0xFE040000u
#define EFR32_DCI_CMD_WRITE_OTP_CONFIG     0xFF000001u
#define EFR32_DCI_CMD_WRITE_SIGN_PUBKEY    0xFF070101u
#define EFR32_DCI_CMD_WRITE_CMD_PUBKEY     0xFF070201u
#define EFR32_DCI_CMD_READ_SIGN_PUBKEY     0xFF080101u
#define EFR32_DCI_CMD_READ_CMD_PUBKEY      0xFF080201u
#define EFR32_DCI_CMD_WRITE_AES128_KEY     0xFF0B0501u
#define EFR32_DCI_CMD_LOCK_DEBUG           0x430C0000u
#define EFR32_DCI_CMD_ENABLE_SECURE_DEBUG  0x430D0000u
#define EFR32_DCI_CMD_DISABLE_SECURE_DEBUG 0x430E0000u
#define EFR32_DCI_CMD_ERASE_DEVICE         0x430F0000u
#define EFR32_DCI_CMD_DISABLE_DEVICE_ERASE 0x43100000u
#define EFR32_DCI_CMD_GET_CHALLENGE        0xFD000001u
#define EFR32_DCI_CMD_ROLL_CHALLENGE       0xFD000101u
#define EFR32_DCI_CMD_OPEN_DEBUG           0xFD010001u

/* Debug unlock option bitmask (sl_se_open_debug):
 * bit 1 = unlock DAP, bit 2 = NS invasive, bit 3 = NS non-invasive,
 * bit 4 = S invasive, bit 5 = S non-invasive. */
#define EFR32_DCI_DEBUG_UNLOCK_ALL         0x0000003Eu
#define EFR32_DCI_ACCESS_CERT_SIZE         156u
#define EFR32_DCI_CHALLENGE_SIG_SIZE       64u
#define EFR32_DCI_UNLOCK_TOKEN_SIZE        (EFR32_DCI_ACCESS_CERT_SIZE + EFR32_DCI_CHALLENGE_SIG_SIZE)

/* Public key slot identifiers */
#define EFR32_DCI_SLOT_SIGN             1u
#define EFR32_DCI_SLOT_COMMAND          2u

/* DCI response status codes (upper 16 bits of response header word) */
#define EFR32_DCI_RESP_OK               0x0000u

/* Low-level DCI command/response transaction on AP #1.
 * tx_words[0] is total byte length (tx_nwords * 4), tx_words[1] is opcode.
 * Returns PEX_OK if DCI succeeded with se_status == 0; PEX_EIO if se_status != 0
 * (actual status written to *se_status_out). */
int efr32_dci_xfer(adiv5_ctx_t *dap, const uint32_t *tx_words, uint32_t tx_nwords,
                   uint32_t *rx_words, uint32_t rx_max_words, uint32_t *rx_nwords_out,
                   uint16_t *se_status_out, uint32_t timeout_ms);

/* Read-only queries */
int efr32_dci_read_se_status(adiv5_ctx_t *dap, uint32_t words_out[9], uint32_t *nwords_out,
                             uint16_t *se_status_out);
int efr32_dci_read_se_serial(adiv5_ctx_t *dap, uint8_t serial_out[16], uint16_t *se_status_out);
int efr32_dci_read_otp_config(adiv5_ctx_t *dap, uint32_t cfg_out[6], uint16_t *se_status_out);
int efr32_dci_read_pubkey(adiv5_ctx_t *dap, uint8_t slot, uint8_t key_out[64],
                          uint16_t *se_status_out);

/* Non-destructive Secure Debug challenge-response (AN1190 / AN1303) */
int efr32_dci_get_challenge(adiv5_ctx_t *dap, uint8_t challenge_out[16], uint16_t *se_status_out);
int efr32_dci_roll_challenge(adiv5_ctx_t *dap, uint8_t challenge_out[16], uint16_t *se_status_out);
int efr32_dci_open_debug(adiv5_ctx_t *dap, uint32_t unlock_bits,
                         const uint8_t *token, uint32_t token_len, uint16_t *se_status_out);

/* Guarded OTP / Key / Lifecycle writes (caller must enforce explicit confirm=true!) */
int efr32_dci_write_pubkey(adiv5_ctx_t *dap, uint8_t slot, const uint8_t key64[64],
                           int verify, uint16_t *se_status_out);
int efr32_dci_write_aes128(adiv5_ctx_t *dap, const uint8_t key16[16], uint16_t *se_status_out);
int efr32_dci_write_otp_config(adiv5_ctx_t *dap, const uint32_t cfg[6], int verify,
                               uint16_t *se_status_out);
int efr32_dci_lock_debug(adiv5_ctx_t *dap, uint16_t *se_status_out);
int efr32_dci_enable_secure_debug(adiv5_ctx_t *dap, uint16_t *se_status_out);
int efr32_dci_disable_secure_debug(adiv5_ctx_t *dap, uint16_t *se_status_out);
int efr32_dci_disable_device_erase(adiv5_ctx_t *dap, uint16_t *se_status_out);
int efr32_dci_erase_device(adiv5_ctx_t *dap, uint16_t *se_status_out);

#endif
