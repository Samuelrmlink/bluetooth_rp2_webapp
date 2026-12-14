#ifndef RL78_PROTO_H
#define RL78_PROTO_H

#include <stdint.h>
#include <stddef.h>
#include "rl78_phy.h"

/* Renesas RL78 Protocol A (R01AN0815) frame delimiters & opcodes */
#define RL78_SOH                0x01u
#define RL78_STX                0x02u
#define RL78_ETX                0x03u
#define RL78_ETB                0x17u
#define RL78_MODE_1WIRE         0x3Au

/* Protocol A commands */
#define RL78_CMD_RESET          0x00u
#define RL78_CMD_VERIFY         0x13u
#define RL78_CMD_BLOCK_ERASE    0x22u
#define RL78_CMD_BLANK_CHECK    0x32u
#define RL78_CMD_PROGRAMMING    0x40u
#define RL78_CMD_BAUD_RATE_SET  0x9Au
#define RL78_CMD_SECURITY_SET   0xA0u
#define RL78_CMD_SECURITY_GET   0xA1u
#define RL78_CMD_CHECKSUM       0xB0u
#define RL78_CMD_SIGNATURE      0xC0u

/* Status bytes (ST1 / ST2) */
#define RL78_ST_ACK             0x06u
#define RL78_ST_ERR_COMMAND     0x04u
#define RL78_ST_ERR_PARAM       0x05u
#define RL78_ST_ERR_PROTECT     0x10u
#define RL78_ST_NACK            0x15u
#define RL78_ST_ERR_ERASE       0x1Au
#define RL78_ST_ERR_BLANK       0x1Bu
#define RL78_ST_ERR_VERIFY      0x1Cu
#define RL78_ST_ERR_WRITE       0x1Fu

/* RL78/L13 flash constants */
#define RL78_BLOCK_SIZE         1024u
#define RL78_DATA_FLASH_BASE    0x0F1000u
#define RL78_MAX_FRAME_DATA     256u

typedef struct {
    uint8_t  device_code[3];
    char     device_name[11];   /* 10 ASCII chars + NUL, trimmed */
    uint32_t code_flash_end;    /* inclusive, e.g. 0x01FFFF for 128 KiB */
    uint32_t code_flash_size;   /* code_flash_end + 1 */
    uint32_t data_flash_end;    /* inclusive, e.g. 0x0F1FFF for 4 KiB */
    uint32_t data_flash_size;
    uint8_t  fw_ver[3];
} rl78_signature_t;

typedef struct {
    uint8_t  raw[8];
    uint8_t  flags;             /* bit 0=chip_erase_dis, bit 1=block_erase_dis, bit 2=write_dis, bit 4=boot_swap_dis */
    uint8_t  boot_cluster;
    uint16_t shield_start;
    uint16_t shield_end;
} rl78_security_t;

typedef struct {
    const rl78_phy_ops_t *phy;
    rl78_phy_cfg_t        cfg;
    uint16_t              vdd_mv;
    uint8_t               mode_freq_mhz;
    uint8_t               connected;
    uint8_t               last_st1;
    uint8_t               last_st2;
    rl78_signature_t      sig;
} rl78_ctx_t;

/* Framing helpers */
uint8_t  rl78_frame_checksum(uint8_t len_byte, const uint8_t *payload, size_t n);
uint16_t rl78_data_checksum16(const uint8_t *data, size_t len);
const char *rl78_status_str(uint8_t st);

/* Session & Protocol A commands */
int rl78_connect(rl78_ctx_t *ctx, const rl78_phy_ops_t *phy,
                 const rl78_phy_cfg_t *cfg, uint16_t vdd_mv);
void rl78_disconnect(rl78_ctx_t *ctx);
int rl78_reset_run(rl78_ctx_t *ctx);

int rl78_cmd_reset(rl78_ctx_t *ctx);
int rl78_cmd_signature(rl78_ctx_t *ctx, rl78_signature_t *out);
int rl78_cmd_block_erase(rl78_ctx_t *ctx, uint32_t addr);
int rl78_cmd_blank_check(rl78_ctx_t *ctx, uint32_t start_addr, uint32_t end_addr, int *is_blank_out);
int rl78_cmd_program(rl78_ctx_t *ctx, uint32_t start_addr, const uint8_t *data, uint32_t len);
int rl78_cmd_verify(rl78_ctx_t *ctx, uint32_t start_addr, const uint8_t *data, uint32_t len);
int rl78_cmd_checksum(rl78_ctx_t *ctx, uint32_t start_addr, uint32_t end_addr, uint16_t *cs_out);
int rl78_cmd_security_get(rl78_ctx_t *ctx, rl78_security_t *out);
int rl78_cmd_security_set(rl78_ctx_t *ctx, const uint8_t sec8[8]);

#endif
