#include "pex.h"
#include "rv_debug.h"

/* Temporarily switch the ADIv6 MEM-AP target to the RISC-V Debug Module APB-AP (0x0000A000).
 * Always restores caller's ap_base / csw / use_sba so AHB5-AP and APB-AP never alias. */
typedef struct {
    uint32_t ap_base;
    uint32_t csw_base;
    uint32_t csw_cur;
    uint8_t  use_sba;
} rv_ap_save_t;

static void rv_ap_enter(adiv5_ctx_t *dap, rv_ap_save_t *sv) {
    sv->ap_base = dap->ap_base;
    sv->csw_base = dap->csw_base;
    sv->csw_cur = dap->csw_cur;
    sv->use_sba = dap->use_sba;
    dap->ap_base = RV_RP2350_AP_BASE;
    dap->csw_base = dap->rv_csw_base;
    dap->csw_cur = 0xFFFFFFFFu;
    dap->select_cache = 0xFFFFFFFFu;
    dap->use_sba = 0u;
}

static void rv_ap_leave(adiv5_ctx_t *dap, const rv_ap_save_t *sv) {
    dap->ap_base = sv->ap_base;
    dap->csw_base = sv->csw_base;
    dap->csw_cur = 0xFFFFFFFFu;
    dap->select_cache = 0xFFFFFFFFu;
    dap->use_sba = sv->use_sba;
}

static int dm_rd_in(adiv5_ctx_t *dap, uint8_t dm_reg, uint32_t *out) {
    return adiv5_mem_read32(dap, (uint32_t)dm_reg * 4u, out);
}

static int dm_wr_in(adiv5_ctx_t *dap, uint8_t dm_reg, uint32_t val) {
    return adiv5_mem_write32(dap, (uint32_t)dm_reg * 4u, val);
}

static uint32_t dmctl_base(const adiv5_ctx_t *dap) {
    return RV_DMCTL_DMACTIVE | (((uint32_t)(dap->rv_hart & 1u)) << RV_DMCTL_HARTSEL_SHIFT);
}

int rv_dm_read(adiv5_ctx_t *dap, uint8_t dm_reg, uint32_t *out) {
    if (!dap || !dap->connected || !out) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = dm_rd_in(dap, dm_reg, out);
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_dm_write(adiv5_ctx_t *dap, uint8_t dm_reg, uint32_t val) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = dm_wr_in(dap, dm_reg, val);
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_dm_init(adiv5_ctx_t *dap) {
    if (!dap || !dap->phy || !dap->is_adiv6) { return PEX_ENOTSUP; }
    uint8_t was_conn = dap->connected;
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    dap->connected = 1u;

    uint32_t idr = 0;
    int rc = adiv5_ap_read(dap, 0u, ADIV5_AP_IDR, &idr);
    if (rc < 0 || idr == 0u || idr == 0xFFFFFFFFu) {
        dap->connected = was_conn;
        rv_ap_leave(dap, &sv);
        return rc < 0 ? rc : PEX_ENOTSUP;
    }

    uint32_t csw = 0;
    if (adiv5_ap_read(dap, 0u, ADIV5_AP_CSW, &csw) == PEX_OK && csw != 0u) {
        dap->rv_csw_base = csw & ~(ADIV5_CSW_SIZE_MASK | ADIV5_CSW_ADDRINC_MASK | (1u << 30));
    } else {
        dap->rv_csw_base = 0x80000000u; /* DbgSwEnable */
    }
    dap->csw_base = dap->rv_csw_base;
    dap->csw_cur = 0xFFFFFFFFu;

    /* Activate RISC-V Debug Module */
    rc = dm_wr_in(dap, RV_DM_DMCONTROL, RV_DMCTL_DMACTIVE);
    if (rc < 0) {
        dap->connected = was_conn;
        rv_ap_leave(dap, &sv);
        return rc;
    }
    uint32_t st = 0;
    for (int i = 0; i < 64; i++) {
        uint32_t ctl = 0;
        if (dm_rd_in(dap, RV_DM_DMCONTROL, &ctl) == PEX_OK && (ctl & RV_DMCTL_DMACTIVE)) {
            break;
        }
    }
    rc = dm_rd_in(dap, RV_DM_DMSTATUS, &st);
    dap->connected = was_conn;
    rv_ap_leave(dap, &sv);
    if (rc < 0) { return rc; }
    uint32_t ver = st & RV_DMST_VERSION_MASK;
    if (ver != 2u && ver != 3u) { return PEX_ENOTSUP; }
    return PEX_OK;
}

int rv_halt(adiv5_ctx_t *dap) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    uint32_t base = dmctl_base(dap);
    int rc = dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_HALTREQ);
    if (rc == PEX_OK) {
        int halted = 0;
        for (int i = 0; i < 200; i++) {
            uint32_t st = 0;
            rc = dm_rd_in(dap, RV_DM_DMSTATUS, &st);
            if (rc < 0) { break; }
            if (st & RV_DMST_ALLHALTED) { halted = 1; break; }
        }
        dm_wr_in(dap, RV_DM_DMCONTROL, base);
        if (rc == PEX_OK && !halted) { rc = PEX_EIO; }
    }
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_resume(adiv5_ctx_t *dap) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    uint32_t base = dmctl_base(dap);
    /* Acknowledge any pending havereset before resuming */
    dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_ACKHAVERESET);
    int rc = dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_RESUMEREQ);
    if (rc == PEX_OK) {
        for (int i = 0; i < 200; i++) {
            uint32_t st = 0;
            rc = dm_rd_in(dap, RV_DM_DMSTATUS, &st);
            if (rc < 0) { break; }
            if (st & (RV_DMST_ALLRESUMEACK | RV_DMST_ALLRUNNING)) { break; }
        }
        dm_wr_in(dap, RV_DM_DMCONTROL, base);
    }
    rv_ap_leave(dap, &sv);
    return rc;
}

static int rv_exec_cmd_in(adiv5_ctx_t *dap, uint32_t cmd, uint32_t *cmderr_out) {
    int rc = dm_wr_in(dap, RV_DM_ABSTRACTCS, RV_ABSCS_CMDERR_MASK);
    if (rc < 0) { return rc; }
    rc = dm_wr_in(dap, RV_DM_COMMAND, cmd);
    if (rc < 0) { return rc; }
    for (int i = 0; i < 100; i++) {
        uint32_t acs = 0;
        rc = dm_rd_in(dap, RV_DM_ABSTRACTCS, &acs);
        if (rc < 0) { return rc; }
        if (!(acs & RV_ABSCS_BUSY)) {
            uint32_t err = (acs & RV_ABSCS_CMDERR_MASK) >> 8;
            if (cmderr_out) { *cmderr_out = err; }
            if (err != 0u) {
                dm_wr_in(dap, RV_DM_ABSTRACTCS, RV_ABSCS_CMDERR_MASK);
                return PEX_EIO;
            }
            return PEX_OK;
        }
    }
    if (cmderr_out) { *cmderr_out = 7u; }
    return PEX_EIO;
}

static int rv_gpr_op_in(adiv5_ctx_t *dap, uint16_t regno, int is_write, uint32_t *val, uint32_t *cmderr_out) {
    if (is_write) {
        int rc = dm_wr_in(dap, RV_DM_DATA0, *val);
        if (rc < 0) { return rc; }
    }
    uint32_t cmd = (2u << 20) | (1u << 17) | (is_write ? (1u << 16) : 0u) | (uint32_t)regno;
    int rc = rv_exec_cmd_in(dap, cmd, cmderr_out);
    if (rc == PEX_OK && !is_write) {
        return dm_rd_in(dap, RV_DM_DATA0, val);
    }
    return rc;
}

static int rv_reg_op_in(adiv5_ctx_t *dap, uint16_t regno, int is_write, uint32_t *val) {
    uint32_t err = 0;
    int rc = rv_gpr_op_in(dap, regno, is_write, val, &err);
    if (rc == PEX_OK || regno >= 0x1000u || err != 2u) {
        return rc;
    }
    /* Hazard3's RISC-V DM only supports GPRs in Abstract Register commands (cmderr=2 on
     * CSRs). Fall back transparently to the 2-word Program Buffer (csrr/csrw via s0/x8). */
    uint32_t saved_s0 = 0;
    rc = rv_gpr_op_in(dap, 0x1008u, 0, &saved_s0, NULL);
    if (rc < 0) { return rc; }

    uint32_t csr = (uint32_t)(regno & 0xFFFu);
    uint32_t insn = is_write
        ? ((csr << 20) | (8u << 15) | (1u << 12) | 0x73u) /* csrrw x0, csr, s0 */
        : ((csr << 20) | (2u << 12) | (8u << 7)  | 0x73u); /* csrrs s0, csr, x0 */
    rc = dm_wr_in(dap, RV_DM_PROGBUF0, insn);
    if (rc == PEX_OK) { rc = dm_wr_in(dap, RV_DM_PROGBUF1, 0x00100073u); } /* ebreak */
    if (rc == PEX_OK) {
        if (is_write) {
            rc = dm_wr_in(dap, RV_DM_DATA0, *val);
            if (rc == PEX_OK) {
                /* transfer=1, write=1, postexec=1 into s0 (0x1008) then execute progbuf */
                rc = rv_exec_cmd_in(dap, (2u << 20) | (1u << 18) | (1u << 17) | (1u << 16) | 0x1008u, NULL);
            }
        } else {
            /* postexec=1 (execute csrr s0, csr; ebreak), then read s0 */
            rc = rv_exec_cmd_in(dap, (2u << 20) | (1u << 18), NULL);
            if (rc == PEX_OK) {
                rc = rv_gpr_op_in(dap, 0x1008u, 0, val, NULL);
            }
        }
    }
    rv_gpr_op_in(dap, 0x1008u, 1, &saved_s0, NULL);
    return rc;
}

int rv_reg_read(adiv5_ctx_t *dap, uint16_t regno, uint32_t *out) {
    if (!dap || !dap->connected || !out) { return PEX_EINVAL; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = rv_reg_op_in(dap, regno, 0, out);
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_reg_write(adiv5_ctx_t *dap, uint16_t regno, uint32_t val) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = rv_reg_op_in(dap, regno, 1, &val);
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_step(adiv5_ctx_t *dap) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    int rc = rv_halt(dap);
    if (rc < 0) { return rc; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    uint32_t dcsr = 0;
    rc = rv_reg_op_in(dap, RV_REG_DCSR, 0, &dcsr);
    if (rc == PEX_OK) {
        uint32_t step_dcsr = dcsr | (1u << 2); /* dcsr.step = 1 */
        rc = rv_reg_op_in(dap, RV_REG_DCSR, 1, &step_dcsr);
    }
    if (rc == PEX_OK) {
        uint32_t base = dmctl_base(dap);
        dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_ACKHAVERESET);
        rc = dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_RESUMEREQ);
        if (rc == PEX_OK) {
            int halted = 0;
            for (int i = 0; i < 200; i++) {
                uint32_t st = 0;
                rc = dm_rd_in(dap, RV_DM_DMSTATUS, &st);
                if (rc < 0) { break; }
                if (st & RV_DMST_ALLHALTED) { halted = 1; break; }
            }
            dm_wr_in(dap, RV_DM_DMCONTROL, base);
            if (rc == PEX_OK && !halted) { rc = PEX_EIO; }
        }
        uint32_t clr_dcsr = dcsr & ~(1u << 2);
        rv_reg_op_in(dap, RV_REG_DCSR, 1, &clr_dcsr);
    }
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_reset(adiv5_ctx_t *dap, int halt_after) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    uint32_t base = dmctl_base(dap);
    uint32_t req = base | RV_DMCTL_NDMRESET |
                   (halt_after ? RV_DMCTL_SETRESETHALT : RV_DMCTL_CLRRESETHALT);
    int rc = dm_wr_in(dap, RV_DM_DMCONTROL, req);
    if (rc == PEX_OK) {
        uint32_t t0 = pex_ms();
        for (int i = 0; i < 64 && (uint32_t)(pex_ms() - t0) < 5u; i++) {
            uint32_t dummy = 0;
            dm_rd_in(dap, RV_DM_DMSTATUS, &dummy);
        }
        rc = dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_ACKHAVERESET |
                      (halt_after ? RV_DMCTL_SETRESETHALT : RV_DMCTL_CLRRESETHALT));
        if (rc == PEX_OK && halt_after) {
            int halted = 0;
            for (int i = 0; i < 200; i++) {
                uint32_t st = 0;
                rc = dm_rd_in(dap, RV_DM_DMSTATUS, &st);
                if (rc < 0) { break; }
                if (st & RV_DMST_ALLHALTED) { halted = 1; break; }
            }
            if (rc == PEX_OK && !halted) { rc = PEX_EIO; }
        }
        dm_wr_in(dap, RV_DM_DMCONTROL, base | RV_DMCTL_ACKHAVERESET | RV_DMCTL_CLRRESETHALT);
    }
    rv_ap_leave(dap, &sv);
    return rc;
}

/* ---- System Bus Access (SBA) memory transfers ----------------------------- */
static int sba_wait_clear(adiv5_ctx_t *dap) {
    for (int i = 0; i < 64; i++) {
        uint32_t cs = 0;
        int rc = dm_rd_in(dap, RV_DM_SBCS, &cs);
        if (rc < 0) { return rc; }
        if (cs & RV_SBCS_SBBUSY) { continue; }
        if (cs & (RV_SBCS_SBERROR_MASK | RV_SBCS_SBBUSYERROR)) {
            dm_wr_in(dap, RV_DM_SBCS, cs & (RV_SBCS_SBERROR_MASK | RV_SBCS_SBBUSYERROR));
            return PEX_EIO;
        }
        return PEX_OK;
    }
    return PEX_EAGAIN;
}

static int sba_prep_in(adiv5_ctx_t *dap, uint32_t sbcs_flags) {
    uint32_t cs = 0;
    int rc = dm_rd_in(dap, RV_DM_SBCS, &cs);
    if (rc < 0) { return rc; }
    if (cs & (RV_SBCS_SBERROR_MASK | RV_SBCS_SBBUSYERROR)) {
        dm_wr_in(dap, RV_DM_SBCS, RV_SBCS_SBERROR_MASK | RV_SBCS_SBBUSYERROR);
    }
    return dm_wr_in(dap, RV_DM_SBCS, sbcs_flags);
}

static int sba_read_one(adiv5_ctx_t *dap, uint32_t addr, uint32_t sbaccess, uint32_t *out) {
    if (!dap || !dap->connected || !out) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = sba_prep_in(dap, (sbaccess << RV_SBCS_SBACCESS_SHIFT) | RV_SBCS_SBREADONADDR);
    if (rc == PEX_OK) { rc = dm_wr_in(dap, RV_DM_SBADDRESS0, addr); }
    if (rc == PEX_OK) { rc = sba_wait_clear(dap); }
    if (rc == PEX_OK) { rc = dm_rd_in(dap, RV_DM_SBDATA0, out); }
    rv_ap_leave(dap, &sv);
    return rc;
}

static int sba_write_one(adiv5_ctx_t *dap, uint32_t addr, uint32_t sbaccess, uint32_t val) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = sba_prep_in(dap, (sbaccess << RV_SBCS_SBACCESS_SHIFT));
    if (rc == PEX_OK) { rc = dm_wr_in(dap, RV_DM_SBADDRESS0, addr); }
    if (rc == PEX_OK) { rc = dm_wr_in(dap, RV_DM_SBDATA0, val); }
    if (rc == PEX_OK) { rc = sba_wait_clear(dap); }
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_sba_read32(adiv5_ctx_t *dap, uint32_t addr, uint32_t *out) {
    return sba_read_one(dap, addr, 2u, out);
}

int rv_sba_write32(adiv5_ctx_t *dap, uint32_t addr, uint32_t val) {
    return sba_write_one(dap, addr, 2u, val);
}

int rv_sba_read16(adiv5_ctx_t *dap, uint32_t addr, uint16_t *out) {
    uint32_t v = 0;
    int rc = sba_read_one(dap, addr, 1u, &v);
    if (rc == PEX_OK && out) { *out = (uint16_t)(v & 0xFFFFu); }
    return rc;
}

int rv_sba_write16(adiv5_ctx_t *dap, uint32_t addr, uint16_t val) {
    return sba_write_one(dap, addr, 1u, (uint32_t)val);
}

int rv_sba_read8(adiv5_ctx_t *dap, uint32_t addr, uint8_t *out) {
    uint32_t v = 0;
    int rc = sba_read_one(dap, addr, 0u, &v);
    if (rc == PEX_OK && out) { *out = (uint8_t)(v & 0xFFu); }
    return rc;
}

int rv_sba_write8(adiv5_ctx_t *dap, uint32_t addr, uint8_t val) {
    return sba_write_one(dap, addr, 0u, (uint32_t)val);
}

int rv_sba_read_words(adiv5_ctx_t *dap, uint32_t addr, uint32_t *dst, uint32_t nwords) {
    if (!dap || !dap->connected || (nwords && !dst)) { return PEX_ESTATE; }
    if (nwords == 0u) { return PEX_OK; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    uint32_t flags = (2u << RV_SBCS_SBACCESS_SHIFT) | RV_SBCS_SBREADONADDR |
                     RV_SBCS_SBAUTOINC | (nwords > 1u ? RV_SBCS_SBREADONDATA : 0u);
    int rc = sba_prep_in(dap, flags);
    if (rc == PEX_OK) { rc = dm_wr_in(dap, RV_DM_SBADDRESS0, addr); }
    for (uint32_t i = 0; rc == PEX_OK && i < nwords; i++) {
        if (i + 1u == nwords && nwords > 1u) {
            /* Disable sbreadondata before final read so SBA doesn't prefetch past end */
            dm_wr_in(dap, RV_DM_SBCS, (2u << RV_SBCS_SBACCESS_SHIFT));
        }
        rc = sba_wait_clear(dap);
        if (rc == PEX_OK) { rc = dm_rd_in(dap, RV_DM_SBDATA0, &dst[i]); }
    }
    rv_ap_leave(dap, &sv);
    return rc;
}

int rv_sba_write_words(adiv5_ctx_t *dap, uint32_t addr, const uint32_t *src, uint32_t nwords) {
    if (!dap || !dap->connected || (nwords && !src)) { return PEX_ESTATE; }
    if (nwords == 0u) { return PEX_OK; }
    rv_ap_save_t sv;
    rv_ap_enter(dap, &sv);
    int rc = sba_prep_in(dap, (2u << RV_SBCS_SBACCESS_SHIFT) | RV_SBCS_SBAUTOINC);
    if (rc == PEX_OK) { rc = dm_wr_in(dap, RV_DM_SBADDRESS0, addr); }
    for (uint32_t i = 0; rc == PEX_OK && i < nwords; i++) {
        rc = dm_wr_in(dap, RV_DM_SBDATA0, src[i]);
        if (rc == PEX_OK) { rc = sba_wait_clear(dap); }
    }
    rv_ap_leave(dap, &sv);
    return rc;
}
