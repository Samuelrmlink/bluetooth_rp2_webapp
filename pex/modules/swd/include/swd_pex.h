#ifndef SWD_PEX_H
#define SWD_PEX_H

#include <stdint.h>

/*
 * Public inter-module C ABI exported by the SWD PEX module (via PEX_EXPORT).
 * Callers discover the loaded SWD instance with pex_find("swd_samd21") (or
 * whatever name it was loaded under), resolve symbols via pex_sym(), and invoke
 * them through pex_call().
 */

/* Callback invoked on RTT up-channel chunks (executed synchronously via pex_call):
 *   void on_rtt_data(uint32_t ch, const uint8_t *data, uint32_t len, void *arg);
 */
typedef void (*swd_rtt_sub_fn)(uint32_t ch, const uint8_t *data, uint32_t len, void *arg);

/* Register a PEX module subscriber for RTT up-channel chunks.
 * mod_name: subscriber's instance name (looked up via pex_find; non-owning).
 * fn_addr:  subscriber's function pointer (thumb bit set on ARM).
 * arg:      opaque user pointer passed as 4th argument.
 * ch_mask:  bitmask of channels (bit 0 = ch 0, ...).
 * Returns subscriber id >= 0 or negative PEX_E*. */
int swd_rtt_subscribe(const char *mod_name, uint32_t fn_addr, void *arg, uint32_t ch_mask);
int swd_rtt_unsubscribe(int sub_id);

/* Write bytes to target RTT down-channel ch; returns bytes written or PEX_E*. */
int swd_rtt_write(uint32_t ch, const void *data, uint32_t len);

/* Read up to cap bytes from the module's local RTT pull ring for channel ch. */
int swd_rtt_read(uint32_t ch, void *out, uint32_t cap);

/* Direct intrusive/unintrusive target access for sibling PEX modules. */
int swd_mem_read32(uint32_t addr, uint32_t *out);
int swd_mem_write32(uint32_t addr, uint32_t val);
int swd_ctl_halt(void);
int swd_ctl_resume(void);
int swd_ctl_reset(int halt_after, int use_nreset);

#endif
