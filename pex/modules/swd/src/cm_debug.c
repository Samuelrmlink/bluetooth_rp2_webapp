#include "pex.h"
#include "cm_debug.h"
#include "targets/cm_stubs.h"

int cm_state(adiv5_ctx_t *ctx, uint32_t *dhcsr_out) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    uint32_t v = 0;
    int rc = adiv5_mem_read32(ctx, CM_DHCSR, &v);
    if (rc == PEX_OK && dhcsr_out) { *dhcsr_out = v; }
    return rc;
}

int cm_halt(adiv5_ctx_t *ctx) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    int rc = adiv5_mem_write32(ctx, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN | CM_DHCSR_C_HALT);
    if (rc < 0) { return rc; }
    for (int i = 0; i < 200; i++) {
        uint32_t v = 0;
        rc = adiv5_mem_read32(ctx, CM_DHCSR, &v);
        if (rc < 0) { return rc; }
        if (v & CM_DHCSR_S_HALT) { return PEX_OK; }
    }
    return PEX_EIO;
}

int cm_resume(adiv5_ctx_t *ctx, int detach) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    uint32_t v = CM_DHCSR_DBGKEY | (detach ? 0u : CM_DHCSR_C_DEBUGEN);
    return adiv5_mem_write32(ctx, CM_DHCSR, v);
}

int cm_step(adiv5_ctx_t *ctx) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    int rc = cm_halt(ctx);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(ctx, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN | CM_DHCSR_C_STEP);
    if (rc < 0) { return rc; }
    for (int i = 0; i < 200; i++) {
        uint32_t v = 0;
        rc = adiv5_mem_read32(ctx, CM_DHCSR, &v);
        if (rc < 0) { return rc; }
        if (v & CM_DHCSR_S_HALT) { return PEX_OK; }
    }
    return PEX_EIO;
}

int cm_reg_read(adiv5_ctx_t *ctx, uint8_t reg_id, uint32_t *val) {
    if (!ctx || !ctx->connected || !val) { return PEX_EINVAL; }
    int rc = adiv5_mem_write32(ctx, CM_DCRSR, (uint32_t)(reg_id & 0x1Fu));
    if (rc < 0) { return rc; }
    for (int i = 0; i < 100; i++) {
        uint32_t dh = 0;
        rc = adiv5_mem_read32(ctx, CM_DHCSR, &dh);
        if (rc < 0) { return rc; }
        if (dh & CM_DHCSR_S_REGRDY) {
            return adiv5_mem_read32(ctx, CM_DCRDR, val);
        }
    }
    return PEX_EIO;
}

int cm_reg_write(adiv5_ctx_t *ctx, uint8_t reg_id, uint32_t val) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    int rc = adiv5_mem_write32(ctx, CM_DCRDR, val);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(ctx, CM_DCRSR, CM_DCRSR_REGWnR | (uint32_t)(reg_id & 0x1Fu));
    if (rc < 0) { return rc; }
    for (int i = 0; i < 100; i++) {
        uint32_t dh = 0;
        rc = adiv5_mem_read32(ctx, CM_DHCSR, &dh);
        if (rc < 0) { return rc; }
        if (dh & CM_DHCSR_S_REGRDY) { return PEX_OK; }
    }
    return PEX_EIO;
}

int cm_reset(adiv5_ctx_t *ctx, int halt_after, int use_nreset) {
    if (!ctx || !ctx->connected || !ctx->phy) { return PEX_ESTATE; }

    uint32_t demcr = 0;
    int rc = adiv5_mem_read32(ctx, CM_DEMCR, &demcr);
    if (rc == PEX_OK) {
        if (halt_after) {
            adiv5_mem_write32(ctx, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN | CM_DHCSR_C_HALT);
            adiv5_mem_write32(ctx, CM_DEMCR, demcr | CM_DEMCR_VC_CORERESET);
        } else {
            adiv5_mem_write32(ctx, CM_DEMCR, demcr & ~CM_DEMCR_VC_CORERESET);
        }
    }
    /* Clear any sticky S_RESET_ST before issuing reset */
    uint32_t dh_clr = 0;
    adiv5_mem_read32(ctx, CM_DHCSR, &dh_clr);

    if (use_nreset) {
        if (!ctx->phy->set_nreset) { return PEX_ENOTSUP; }
        rc = ctx->phy->set_nreset(1);
        if (rc < 0) { return rc; }
        uint32_t t0 = pex_ms();
        while ((uint32_t)(pex_ms() - t0) < 5u) { }
        rc = ctx->phy->set_nreset(0);
        if (rc < 0) { return rc; }
    } else {
        rc = adiv5_mem_write32(ctx, CM_AIRCR, CM_AIRCR_VECTKEY | CM_AIRCR_SYSRESETREQ);
        if (rc < 0) { return rc; }
    }

    /* Reset can clear AP CSW (e.g. RP2350 AHB5-AP SProt resets to Non-Secure) and DP SELECT */
    ctx->select_cache = 0xFFFFFFFFu;
    ctx->csw_cur = 0xFFFFFFFFu;

    uint32_t start = pex_ms();
    int saw_reset = 0;
    for (int tries = 0; ; tries++) {
        uint32_t dh = 0;
        if (adiv5_mem_read32(ctx, CM_DHCSR, &dh) == PEX_OK) {
            if (dh & (1u << 25)) { saw_reset = 1; } /* S_RESET_ST */
            if ((saw_reset || tries >= 8) && (!halt_after || (dh & CM_DHCSR_S_HALT))) {
                if (halt_after) {
                    adiv5_mem_write32(ctx, CM_DEMCR, demcr & ~CM_DEMCR_VC_CORERESET);
                }
                return PEX_OK;
            }
        }
        if ((uint32_t)(pex_ms() - start) > 200u) { break; }
    }
    return halt_after ? PEX_EIO : PEX_OK;
}

static int cm_wait_halt(adiv5_ctx_t *ctx, uint32_t timeout_ms) {
    uint32_t t0 = pex_ms();
    for (;;) {
        uint32_t dh = 0;
        int rc = adiv5_mem_read32(ctx, CM_DHCSR, &dh);
        if (rc == PEX_OK && (dh & CM_DHCSR_S_HALT)) { return PEX_OK; }
        if (rc < 0 && rc != PEX_EAGAIN) { return rc; }
        if ((uint32_t)(pex_ms() - t0) >= timeout_ms) { return PEX_EAGAIN; }
    }
}

int cm_write_trampoline(adiv5_ctx_t *ctx, uint32_t tramp_addr) {
    static const uint32_t tramp[2] = { CM_TRAMP_W0, CM_TRAMP_W1 };
    return adiv5_mem_write_words(ctx, tramp_addr, tramp, 2u);
}

int cm_call_start(adiv5_ctx_t *ctx, uint32_t tramp_addr, uint32_t stack_top, uint32_t fn,
                  int nargs, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    if (!ctx || !ctx->connected || !fn) { return PEX_EINVAL; }
    int rc;
    if (nargs >= 1 && (rc = cm_reg_write(ctx, 0u, r0)) < 0) { return rc; }
    if (nargs >= 2 && (rc = cm_reg_write(ctx, 1u, r1)) < 0) { return rc; }
    if (nargs >= 3 && (rc = cm_reg_write(ctx, 2u, r2)) < 0) { return rc; }
    if (nargs >= 4 && (rc = cm_reg_write(ctx, 3u, r3)) < 0) { return rc; }
    if ((rc = cm_reg_write(ctx, 4u, fn | 1u)) < 0) { return rc; }
    if ((rc = cm_reg_write(ctx, 13u, stack_top)) < 0) { return rc; }
    if ((rc = cm_reg_write(ctx, 15u, tramp_addr)) < 0) { return rc; }
    if ((rc = cm_reg_write(ctx, 16u, 0x01000000u)) < 0) { return rc; }
    return adiv5_mem_write32(ctx, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN);
}

int cm_call_poll(adiv5_ctx_t *ctx, uint32_t *r0_out) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
    uint32_t dh = 0;
    int rc = adiv5_mem_read32(ctx, CM_DHCSR, &dh);
    if (rc < 0) { return (rc == PEX_EAGAIN) ? PEX_EPENDING : rc; }
    if (!(dh & CM_DHCSR_S_HALT)) { return PEX_EPENDING; }
    if (r0_out) {
        if ((rc = cm_reg_read(ctx, 0u, r0_out)) < 0) { return rc; }
    }
    return PEX_OK;
}

int cm_call_fn(adiv5_ctx_t *ctx, uint32_t tramp_addr, uint32_t stack_top, uint32_t fn,
               int nargs, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
               uint32_t *r0_out, uint32_t timeout_ms) {
    int rc = cm_call_start(ctx, tramp_addr, stack_top, fn, nargs, r0, r1, r2, r3);
    if (rc < 0) { return rc; }
    if ((rc = cm_wait_halt(ctx, timeout_ms)) < 0) { return rc; }
    if (r0_out) {
        if ((rc = cm_reg_read(ctx, 0u, r0_out)) < 0) { return rc; }
    }
    return PEX_OK;
}

#ifdef CONFIG_SWD_FLASHER_STUB
int cm_start_crc32_stub(adiv5_ctx_t *ctx, uint32_t ram_base, uint32_t stack_top,
                        uint32_t addr, uint32_t len, uint32_t seed_crc) {
    if (!ctx || !ctx->connected) { return PEX_EINVAL; }
    if (!SWD_FLASHER_STUB_ENABLED(ctx)) { return PEX_ENOTSUP; }

    int rc = cm_halt(ctx);
    if (rc < 0) { return rc; }
    adiv5_mem_write32(ctx, 0xE000E180u, 0xFFFFFFFFu);

    uint32_t code_addr = ram_base + 0x20u;
    uint32_t lut_addr  = ram_base + 0x200u;
    if ((rc = cm_write_trampoline(ctx, ram_base)) < 0) { return rc; }
    if ((rc = adiv5_mem_write_words(ctx, code_addr, k_cm_stub_crc32,
                                    (uint32_t)(sizeof(k_cm_stub_crc32) / 4u))) < 0) {
        return rc;
    }
    return cm_call_start(ctx, ram_base, stack_top, code_addr,
                         4, addr, len, lut_addr, seed_crc);
}

int cm_run_crc32_stub(adiv5_ctx_t *ctx, uint32_t ram_base, uint32_t stack_top,
                      uint32_t addr, uint32_t len, uint32_t seed_crc, uint32_t *crc_out) {
    if (!ctx || !ctx->connected || !crc_out) { return PEX_EINVAL; }
    if (!SWD_FLASHER_STUB_ENABLED(ctx)) { return PEX_ENOTSUP; }
    if (len == 0u) { *crc_out = seed_crc; return PEX_OK; }
    int rc = cm_start_crc32_stub(ctx, ram_base, stack_top, addr, len, seed_crc);
    if (rc < 0) { return rc; }
    if ((rc = cm_wait_halt(ctx, 350u)) < 0) { return rc; }
    return cm_reg_read(ctx, 0u, crc_out);
}
#endif
