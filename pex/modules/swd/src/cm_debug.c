#include "pex.h"
#include "cm_debug.h"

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
            adiv5_mem_write32(ctx, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN);
            adiv5_mem_write32(ctx, CM_DEMCR, demcr | CM_DEMCR_VC_CORERESET);
        } else {
            adiv5_mem_write32(ctx, CM_DEMCR, demcr & ~CM_DEMCR_VC_CORERESET);
        }
    }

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

    uint32_t start = pex_ms();
    for (;;) {
        uint32_t dh = 0;
        if (adiv5_mem_read32(ctx, CM_DHCSR, &dh) == PEX_OK) {
            if (!halt_after || (dh & CM_DHCSR_S_HALT)) {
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
