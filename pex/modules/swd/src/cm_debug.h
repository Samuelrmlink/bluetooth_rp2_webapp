#ifndef SWD_CM_DEBUG_H
#define SWD_CM_DEBUG_H

#include <stdint.h>
#include "adiv5.h"

/* ARMv6-M / ARMv7-M / ARMv8-M Core Debug & SCB registers */
#define CM_AIRCR             0xE000ED0Cu
#define CM_AIRCR_VECTKEY     (0x05FA0000u)
#define CM_AIRCR_SYSRESETREQ (1u << 2)

#define CM_DHCSR             0xE000EDF0u
#define CM_DHCSR_DBGKEY      (0xA05F0000u)
#define CM_DHCSR_C_DEBUGEN   (1u << 0)
#define CM_DHCSR_C_HALT      (1u << 1)
#define CM_DHCSR_C_STEP      (1u << 2)
#define CM_DHCSR_S_REGRDY    (1u << 16)
#define CM_DHCSR_S_HALT      (1u << 17)
#define CM_DHCSR_S_SLEEP     (1u << 18)
#define CM_DHCSR_S_LOCKUP    (1u << 19)
#define CM_DHCSR_S_RESET_ST  (1u << 25)

#define CM_DCRSR             0xE000EDF4u
#define CM_DCRSR_REGWnR      (1u << 16)
#define CM_DCRDR             0xE000EDF8u

#define CM_DEMCR             0xE000EDFCu
#define CM_DEMCR_VC_CORERESET (1u << 0)

int cm_halt(adiv5_ctx_t *ctx);
int cm_resume(adiv5_ctx_t *ctx, int detach);
int cm_step(adiv5_ctx_t *ctx);
int cm_state(adiv5_ctx_t *ctx, uint32_t *dhcsr_out);
int cm_reg_read(adiv5_ctx_t *ctx, uint8_t reg_id, uint32_t *val);
int cm_reg_write(adiv5_ctx_t *ctx, uint8_t reg_id, uint32_t val);
int cm_reset(adiv5_ctx_t *ctx, int halt_after, int use_nreset);

/* Write {blx r4; bkpt #0; nop; b .} trampoline at tramp_addr and invoke fn in Thumb mode. */
int cm_write_trampoline(adiv5_ctx_t *ctx, uint32_t tramp_addr);
int cm_call_start(adiv5_ctx_t *ctx, uint32_t tramp_addr, uint32_t stack_top, uint32_t fn,
                  int nargs, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
int cm_call_poll(adiv5_ctx_t *ctx, uint32_t *r0_out);
int cm_call_fn(adiv5_ctx_t *ctx, uint32_t tramp_addr, uint32_t stack_top, uint32_t fn,
               int nargs, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
               uint32_t *r0_out, uint32_t timeout_ms);

#ifdef CONFIG_SWD_FLASHER_STUB
/* Execute or asynchronously start the Thumb-1 IEEE 802.3 CRC-32 stub in target SRAM. */
int cm_start_crc32_stub(adiv5_ctx_t *ctx, uint32_t ram_base, uint32_t stack_top,
                        uint32_t addr, uint32_t len, uint32_t seed_crc);
int cm_run_crc32_stub(adiv5_ctx_t *ctx, uint32_t ram_base, uint32_t stack_top,
                      uint32_t addr, uint32_t len, uint32_t seed_crc, uint32_t *crc_out);
#endif

#endif
