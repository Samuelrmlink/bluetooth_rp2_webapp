/*
 * Cooperative non-starvation regression test for PEX XIP install, incremental
 * compaction, single-verify readback, and taskless BLE module pex_stop().
 *
 * Verifies:
 *   1. Large (140+ KB, 35-36 sectors) cooperative installs (both Model B PIC
 *      and Model A reloc, signed & non-4KB-aligned):
 *        - begin() performs 0 flash erases and 0 flash programs
 *        - EVERY step() performs <= 1 flash erase AND <= 1 flash program call
 *        - Interleaved BLE/BTstack poll runs after every single sector
 *        - Signature verifier runs at most ONCE (no redundant 2nd uECC_verify)
 *        - Installed module passes pex_xip_verify() and pex_load_installed()
 *   2. Synchronous pex_install() also verifies signature ONCE (no 2nd verify).
 *   3. Incremental compaction (pex_xip_compact_begin / pex_xip_compact_step):
 *        - begin() performs 0 flash erases and 0 flash programs
 *        - EVERY step() performs <= 1 flash erase AND <= 1 flash program call
 *          (even across overlapping slide-down moves with journal commits!)
 *        - Preserves all remaining modules byte-for-byte
 *        - Automatic incremental compaction inside cooperative install when
 *          the partition is fragmented (free >= need, largest < need)
 *   4. Taskless BLE PEX module pex_stop():
 *        - PEX_APP_RUN returning PEX_OK with 0 tasks stays PEX_ST_RUNNING
 *        - pex_stop() invokes BOTH PEX_APP_STOP and on_stop(m) (cleaning up
 *          simulated GATT services / BLE callbacks) even when m->tasks == 0
 *        - Modules calling pex_app_exit() still transition to PEX_ST_EXITED
 *        - Task-based modules still transition RUNNING -> EXITED when done
 *
 * Build & run:
 *   GEN=build-pico2w-check/pex_gen
 *   gcc -Wall -Wextra -Werror -DPEX_FORCE_TARGET=2 -DPEX_FORCE_FEATURES=5 \
 *       -Ipex/runtime -Ipex/sdk/include -I$GEN -I$GEN/include \
 *       test/host/pex_coop_install_test.c \
 *       pex/runtime/pex_core.c pex/runtime/pex_load.c pex/runtime/pex_mem.c \
 *       pex/runtime/pex_sched.c pex/runtime/pex_hash.c pex/runtime/pex_xip.c \
 *       pex/runtime/groups/pex_json.c \
 *       $GEN/pex_host_core.c $GEN/pex_host_log.c $GEN/pex_host_mem.c \
 *       $GEN/pex_host_sched.c $GEN/pex_host_pex.c $GEN/pex_host_json.c \
 *       -o /tmp/pex_coop_install_test && /tmp/pex_coop_install_test
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pex_internal.h"
#include "pex_xip.h"

static int g_checks, g_fails;
#define CHECK(cond, ...)                                                                        \
    do {                                                                                        \
        g_checks++;                                                                             \
        if (!(cond)) {                                                                          \
            g_fails++;                                                                          \
            printf("FAIL %s:%d (%s): ", __FILE__, __LINE__, #cond);                             \
            printf(__VA_ARGS__);                                                                \
            printf("\n");                                                                       \
        }                                                                                       \
    } while (0)

/* ---- host port stubs + synthetic trampoline for lifecycle tests ------------ */
static uint32_t s_now_ms;
static int s_quiet = 1;

uint32_t pex_port_ms(void) { return s_now_ms; }
uint64_t pex_port_us(void) { return (uint64_t)s_now_ms * 1000ull; }
void pex_port_log(int level, const char *line) {
    if (!s_quiet || level == PEX_LOG_ERR) {
        printf("  | %s\n", line);
    }
}
void pex_port_code_sync(void *p, uint32_t n) { (void)p; (void)n; }
int pex_port_stack_bounds(uintptr_t *lo, uintptr_t *hi) { (void)lo; (void)hi; return 0; }
void pex_port_slice_arm(uint32_t ms) { (void)ms; }
void pex_port_slice_disarm(void) {}
uintptr_t pex_get_sp(void) { return 0; }

/* Simulated module behavior driven by pex_tramp() for Test C */
enum {
    MOD_BEHAVIOR_NONE = 0,
    MOD_BEHAVIOR_TASKLESS_BLE,
    MOD_BEHAVIOR_EXPLICIT_EXIT,
    MOD_BEHAVIOR_WITH_TASK,
};

static int s_mod_behavior = MOD_BEHAVIOR_NONE;
static int s_init_calls, s_run_calls, s_stop_calls, s_deinit_calls;
static int s_on_stop_calls, s_gatt_services_active, s_bt_listeners_active;
static int s_task_ran;

static int dummy_task_cb(void *arg) {
    (void)arg;
    s_task_ran++;
    return PEX_TASK_DONE;
}

uint64_t pex_tramp(uint32_t sb, uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    (void)sb; (void)a2; (void)a3;
    if (s_mod_behavior == MOD_BEHAVIOR_NONE) { return 0; }
    /* Distinguish task callback (fn == 0xDEAD0001) from pex_main(host, reason, arg). */
    if (fn == 0xDEAD0001u) {
        return (uint64_t)(uint32_t)dummy_task_cb(NULL);
    }
    (void)a0;
    uint32_t reason = a1;
    switch (reason) {
    case PEX_INIT:
        s_init_calls++;
        return PEX_OK;
    case PEX_APP_RUN:
        s_run_calls++;
        if (s_mod_behavior == MOD_BEHAVIOR_TASKLESS_BLE) {
            /* Registers GATT services & BT listener, schedules ZERO tasks! */
            s_gatt_services_active = 2;
            s_bt_listeners_active = 1;
            return PEX_OK;
        }
        if (s_mod_behavior == MOD_BEHAVIOR_EXPLICIT_EXIT) {
            pex_app_exit(0);
            return PEX_OK;
        }
        if (s_mod_behavior == MOD_BEHAVIOR_WITH_TASK) {
            pex_sched_post((pex_task_fn)(uintptr_t)0xDEAD0001u, NULL);
            return PEX_OK;
        }
        return PEX_OK;
    case PEX_APP_STOP:
        s_stop_calls++;
        return PEX_OK;
    case PEX_DEINIT:
        s_deinit_calls++;
        return PEX_OK;
    default:
        return PEX_OK;
    }
}

static void test_on_stop(pex_mod_t *m) {
    (void)m;
    s_on_stop_calls++;
    /* Mirrors src/pex/pex_gw.c:on_stop() calling pex_gw_bt_unload(m). */
    s_gatt_services_active = 0;
    s_bt_listeners_active = 0;
}

/* ---- simulated 512 KB NOR flash with strict per-tick budget counters -------- */
#define FSEC 128u
#define FSIZE (FSEC * 4096u)
static uint8_t s_flash[FSIZE];

static uint32_t s_step_erases, s_step_progs, s_step_prog_bytes;
static uint32_t s_total_erases, s_total_progs;
static uint32_t s_verify_calls;

static void reset_step_counters(void) {
    s_step_erases = 0;
    s_step_progs = 0;
    s_step_prog_bytes = 0;
}

static int fl_erase(void *ctx, uint32_t off) {
    (void)ctx;
    if ((off % 4096u) != 0 || off >= FSIZE) { return -1; }
    memset(s_flash + off, 0xFF, 4096u);
    s_step_erases++;
    s_total_erases++;
    return 0;
}

static int fl_prog(void *ctx, uint32_t off, const void *src, uint32_t n) {
    (void)ctx;
    if ((off % 256u) != 0 || (n % 256u) != 0 || off + n > FSIZE) { return -1; }
    const uint8_t *p = (const uint8_t *)src;
    for (uint32_t i = 0; i < n; i++) {
        s_flash[off + i] &= p[i];
    }
    s_step_progs++;
    s_step_prog_bytes += n;
    s_total_progs++;
    return 0;
}

static const pex_flash_t s_fl = {
    .size = FSIZE,
    .exec_base = 0x10400000u,
    .read_base = (uintptr_t)s_flash,
    .erase = fl_erase,
    .prog = fl_prog,
    .ctx = NULL,
};

/* Deterministic test signature verifier (counts every call!). */
static int test_verify(uint16_t alg, uint16_t key, const uint8_t digest[32],
                       const uint8_t *sig, uint32_t n) {
    (void)key;
    s_verify_calls++;
    if (alg != 1 || n != 64) { return -1; }
    if (memcmp(sig, digest, 32) != 0 || memcmp(sig + 32, digest, 32) != 0) { return -1; }
    return 0;
}

static uint8_t s_pool[256 * 1024] __attribute__((aligned(8)));

static void boot_fresh(bool clean_flash) {
    pex_unload_all();
    if (clean_flash) {
        memset(s_flash, 0xFF, sizeof s_flash);
    }
    s_total_erases = 0;
    s_total_progs = 0;
    s_verify_calls = 0;
    reset_step_counters();
    pex_config_t cfg = {
        .pool = s_pool,
        .pool_size = sizeof s_pool,
        .policy = PEX_POLICY_ALLOW_UNSIGNED,
        .verify = test_verify,
        .host_name = "coop-test",
        .flash = &s_fl,
        .on_stop = test_on_stop,
    };
    int rc = pex_init(&cfg);
    CHECK(rc == PEX_OK, "pex_init failed: %d", rc);
}

/* ---- synthetic .pex builder (compliant layout: META & RELOC before image) --- */
static void w32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void w16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }

typedef struct {
    uint8_t *p;
    uint32_t n;
    char name[24];
} modfile_t;

static uint32_t s_rng = 0x12345678u;
static uint32_t xrnd(void) {
    s_rng = s_rng * 1664525u + 1013904223u;
    return s_rng;
}

static modfile_t make_mod(const char *name, uint32_t text, uint32_t ro, uint32_t data,
                          uint32_t bss, bool pic, bool sign, uint32_t seed, uint32_t reloc_every,
                          uint32_t flags_extra, uint32_t entry_off) {
    modfile_t f;
    memset(&f, 0, sizeof f);
    snprintf(f.name, sizeof f.name, "%s", name);
    text &= ~3u;
    ro &= ~3u;
    data &= ~3u;
    uint32_t code = text + ro;
    uint32_t img = code + data;
    uint32_t nro_c = 0, nro_w = 0;
    uint32_t *roc = calloc(code / 4 + 2, 4);
    uint32_t *row = calloc(code / 4 + 2, 4);
    if (!pic && reloc_every) {
        for (uint32_t w = 1; w * 4 + 4 <= code; w += reloc_every) {
            if ((w / reloc_every) & 1u) {
                row[nro_w++] = (w * 4u) | PEX_RELOC_TO_RW;
            } else {
                roc[nro_c++] = w * 4u;
            }
        }
    }
    uint32_t nro = nro_c + nro_w;
    uint32_t nl = (uint32_t)strlen(f.name);
    uint32_t meta_sz = 4u + ((nl + 3u) & ~3u);
    uint32_t reloc_sz = 8u + 4u * nro;
    uint32_t nsec = 2u + (sign ? 1u : 0u);
    uint32_t sec_off = PEX_HEADER_SIZE;
    uint32_t meta_off = sec_off + 12u * nsec;
    uint32_t reloc_off = meta_off + meta_sz;
    uint32_t image_off = (reloc_off + reloc_sz + 7u) & ~7u;
    uint32_t sig_off = image_off + img;
    uint32_t size = sig_off + (sign ? 68u : 0u);

    f.p = calloc(size, 1);
    f.n = size;
    uint8_t *b = f.p;
    uint32_t flags = (pic ? (PEX_F_PIC | PEX_F_XIP_OK) : 0u) | flags_extra;
    w32(b + 0, PEX_MAGIC);
    w16(b + 4, 1);
    w16(b + 6, 0);
    w16(b + 8, PEX_HEADER_SIZE);
    w16(b + 10, PEX_TARGET_ARMV8M_MAIN);
    w32(b + 12, size);
    w32(b + 16, 5);
    w16(b + 20, PEX_API_MAJOR);
    w16(b + 22, PEX_API_MINOR);
    w32(b + 24, flags);
    w32(b + 28, 0x01000001u);
    w32(b + 32, img);
    w32(b + 36, text);
    w32(b + 40, ro);
    w32(b + 44, data);
    w32(b + 48, bss);
    w32(b + 52, 0);
    w32(b + 56, entry_off);
    w32(b + 60, nsec);
    w32(b + 64, sec_off);
    w32(b + 68, image_off);

    uint32_t at = sec_off;
    w16(b + at, PEX_SEC_META);  w32(b + at + 4, meta_off);  w32(b + at + 8, meta_sz);  at += 12;
    w16(b + at, PEX_SEC_RELOC); w32(b + at + 4, reloc_off); w32(b + at + 8, reloc_sz); at += 12;
    if (sign) {
        w16(b + at, PEX_SEC_SIG); w32(b + at + 4, sig_off); w32(b + at + 8, 68);
    }

    w16(b + meta_off, PEX_META_NAME);
    w16(b + meta_off + 2, (uint16_t)nl);
    memcpy(b + meta_off + 4, f.name, nl);

    w32(b + reloc_off, nro);
    w32(b + reloc_off + 4, 0);
    for (uint32_t i = 0; i < nro_c; i++) { w32(b + reloc_off + 8 + 4 * i, roc[i]); }
    for (uint32_t i = 0; i < nro_w; i++) { w32(b + reloc_off + 8 + 4 * (nro_c + i), row[i]); }

    uint32_t x = seed ? seed : 1u;
    for (uint32_t i = 0; i + 4 <= img; i += 4) {
        x = x * 1664525u + 1013904223u;
        w32(b + image_off + i, x);
    }
    for (uint32_t i = 0; i < nro_c; i++) { w32(b + image_off + roc[i], (xrnd() % code) & ~3u); }
    for (uint32_t i = 0; i < nro_w; i++) {
        w32(b + image_off + (row[i] & 0x7FFFFFFFu), (xrnd() % (data + bss + 4u)) & ~3u);
    }

    pex_sha256_t sh;
    uint8_t dig[32];
    pex_sha256_init(&sh);
    pex_sha256_update(&sh, b + image_off, img);
    pex_sha256_final(&sh, dig);
    memcpy(b + 76, dig, 16);
    w32(b + 72, 0);
    w32(b + 72, pex_crc32_update(0, b, sig_off));
    if (sign) {
        pex_sha256_init(&sh);
        pex_sha256_update(&sh, b, sig_off);
        pex_sha256_final(&sh, dig);
        w16(b + sig_off, 1);
        w16(b + sig_off + 2, 1);
        memcpy(b + sig_off + 4, dig, 32);
        memcpy(b + sig_off + 36, dig, 32);
    }
    free(roc);
    free(row);
    return f;
}

/* ---- cooperative LFS-style install stepper (mirrors src/pex/pex_gw_xip.c) --- */
enum { CS_IDLE = 0, CS_STREAM, CS_COMPACT, CS_FINISH };

typedef struct {
    int stage;
    const uint8_t *data;
    uint32_t size, pos;
    pex_install_t *sess;
    bool compacted;
} coop_inst_t;

static int coop_install_begin(coop_inst_t *ci, const uint8_t *data, uint32_t size) {
    memset(ci, 0, sizeof *ci);
    ci->sess = pex_install_begin(PEX_INSTALL_NO_COMPACT);
    if (!ci->sess) { return pex__errcode ? pex__errcode : PEX_ENOMEM; }
    ci->stage = CS_STREAM;
    ci->data = data;
    ci->size = size;
    ci->pos = 0;
    ci->compacted = false;
    return PEX_EPENDING;
}

static int coop_install_step(coop_inst_t *ci) {
    if (ci->stage == CS_COMPACT) {
        int rc = pex_xip_compact_step();
        if (rc == PEX_EPENDING) { return PEX_EPENDING; }
        if (rc < 0) { ci->stage = CS_IDLE; return rc; }
        ci->pos = 0;
        ci->compacted = true;
        ci->sess = pex_install_begin(PEX_INSTALL_NO_COMPACT);
        if (!ci->sess) { ci->stage = CS_IDLE; return pex__errcode ? pex__errcode : PEX_ENOMEM; }
        ci->stage = CS_STREAM;
        return PEX_EPENDING;
    }
    if (ci->stage == CS_STREAM) {
        uint32_t budget = 4096u - (ci->pos % 4096u);
        uint32_t left = ci->size - ci->pos;
        if (budget > left) { budget = left; }
        /* Feed in 512-byte chunks exactly like LittleFS fs_fread in pex_gw_xip.c */
        uint32_t fed = 0;
        int wrc = PEX_OK;
        while (fed < budget) {
            uint32_t take = budget - fed;
            if (take > 512u) { take = 512u; }
            wrc = pex_install_write(ci->sess, ci->data + ci->pos, take);
            ci->pos += take;
            fed += take;
            if (wrc != PEX_OK) { break; }
        }
        if (wrc == PEX_DONE) {
            ci->stage = CS_FINISH;
            return PEX_EPENDING;
        }
        if (wrc == PEX_ENOSPC && !ci->compacted && pex_xip_needs_compact(ci->size)) {
            pex_install_abort(ci->sess);
            ci->sess = NULL;
            int crc = pex_xip_compact_begin();
            if (crc == PEX_EPENDING) {
                ci->stage = CS_COMPACT;
                return PEX_EPENDING;
            }
            ci->stage = CS_IDLE;
            return crc < 0 ? crc : PEX_ENOSPC;
        }
        if (wrc != PEX_OK) {
            pex_install_t *s = ci->sess;
            ci->sess = NULL;
            int e = pex_install_end(s);
            ci->stage = CS_IDLE;
            return e < 0 ? e : wrc;
        }
        if (ci->pos >= ci->size) {
            ci->stage = CS_FINISH;
        }
        return PEX_EPENDING;
    }
    if (ci->stage == CS_FINISH) {
        pex_install_t *s = ci->sess;
        ci->sess = NULL;
        int slot = pex_install_end(s);
        ci->stage = CS_IDLE;
        return slot;
    }
    return PEX_ESTATE;
}

/* ---- Test A: 140+ KB cooperative install budget (Model B & Model A) -------- */
static void test_coop_install_budget(const char *label, bool pic) {
    boot_fresh(true);
    /* ~143 KB = 35-36 sectors (non-4KB-aligned, signed!) */
    modfile_t f = make_mod(pic ? "big_pic" : "big_reloc",
                           120000u, 22000u, 1200u, 512u,
                           pic, true, pic ? 101u : 202u, pic ? 0u : 29u, 0u, 0u);
    uint32_t n_sectors = (f.n + 4095u) / 4096u;
    CHECK(n_sectors >= 35u, "%s: expected >= 35 sectors, got %u (%u bytes)", label, n_sectors, f.n);

    coop_inst_t ci;
    reset_step_counters();
    int rc = coop_install_begin(&ci, f.p, f.n);
    CHECK(rc == PEX_EPENDING, "%s: begin rc=%d", label, rc);
    CHECK(s_step_erases == 0 && s_step_progs == 0,
          "%s: begin must do 0 erases & 0 progs (got %u/%u)", label, s_step_erases, s_step_progs);

    uint32_t bt_polls = 0;
    uint32_t max_erases_per_step = 0;
    uint32_t max_progs_per_step = 0;
    uint32_t steps = 0;
    while (rc == PEX_EPENDING) {
        /* Interleaved BTstack / BLE / Wi-Fi poll between every single step! */
        bt_polls++;
        reset_step_counters();
        rc = coop_install_step(&ci);
        steps++;
        if (s_step_erases > max_erases_per_step) { max_erases_per_step = s_step_erases; }
        if (s_step_progs > max_progs_per_step) { max_progs_per_step = s_step_progs; }
        CHECK(s_step_erases <= 1u, "%s step %u: erases=%u (> 1!)", label, steps, s_step_erases);
        CHECK(s_step_progs <= 1u, "%s step %u: progs=%u (> 1!)", label, steps, s_step_progs);
        if (steps > 500u) {
            CHECK(false, "%s: did not terminate in 500 steps", label);
            break;
        }
    }
    CHECK(rc >= 0, "%s: final install failed rc=%d (%s)", label, rc, pex_errmsg());
    CHECK(bt_polls >= n_sectors, "%s: bt_polls=%u < n_sectors=%u", label, bt_polls, n_sectors);
    CHECK(s_verify_calls == 1u, "%s: expected exactly 1 signature verify, got %u", label, s_verify_calls);
    CHECK(max_erases_per_step == 1u && max_progs_per_step == 1u,
          "%s: max per-step ops=%u/%u", label, max_erases_per_step, max_progs_per_step);

    /* Integrity + in-place verification + load */
    s_verify_calls = 0;
    CHECK(pex_xip_verify(f.name) == PEX_OK, "%s: pex_xip_verify failed: %s", label, pex_errmsg());
    CHECK(s_verify_calls == 1u, "%s: pex_xip_verify called verify %u times", label, s_verify_calls);
    pex_installed_t in;
    CHECK(pex_installed_find(f.name, &in) >= 0 && in.file_size == f.n && in.signed_,
          "%s: installed metadata mismatch", label);
    if (pic) {
        CHECK(memcmp(s_flash + in.offset, f.p, f.n) == 0, "%s: PIC flash bytes differ", label);
    }
    int err = 0;
    pex_mod_t *m = pex_load_installed(f.name, NULL, &err);
    CHECK(m != NULL && err == PEX_OK, "%s: pex_load_installed failed: %d %s", label, err, pex_errmsg());
    if (m) {
        pex_info_t inf;
        pex_info(m, &inf);
        CHECK(inf.xip, "%s: expected XIP load", label);
        CHECK(pex_unload(m) == PEX_OK, "%s: unload failed", label);
    }

    /* Re-installing same build must do 0 flash erases and 0 flash progs */
    uint32_t er0 = s_total_erases, pr0 = s_total_progs;
    rc = coop_install_begin(&ci, f.p, f.n);
    while (rc == PEX_EPENDING) { rc = coop_install_step(&ci); }
    CHECK(rc >= 0 && s_total_erases == er0 && s_total_progs == pr0,
          "%s: same-build re-install wrote flash (%u/%u)", label, s_total_erases - er0, s_total_progs - pr0);

    printf("  [PASS] %-28s %u sectors, %u steps, %u bt_polls, max %u erase / %u prog per step, 1 verify\n",
           label, n_sectors, steps, bt_polls, max_erases_per_step, max_progs_per_step);
    free(f.p);
}

/* ---- Test A3: pex_install() single signature verification check ------------ */
static void test_sync_install_single_verify(void) {
    boot_fresh(true);
    modfile_t f = make_mod("sync_signed", 16000u, 4000u, 400u, 128u, false, true, 303u, 17u, 0u, 0u);
    s_verify_calls = 0;
    int slot = pex_install_mem(f.p, f.n, 0);
    CHECK(slot >= 0, "sync signed install failed: %d %s", slot, pex_errmsg());
    CHECK(s_verify_calls == 1u,
          "pex_install() must verify signature ONCE (eliminating 2nd uECC_verify), got %u", s_verify_calls);
    CHECK(pex_xip_verify(f.name) == PEX_OK, "sync signed verify failed: %s", pex_errmsg());
    printf("  [PASS] %-28s pex_install() verified signature once (no redundant 2nd verify)\n", "sync_single_verify");
    free(f.p);
}

/* ---- Test B: Incremental compaction + fragmented auto-compact install ------ */
static void test_incremental_compaction(void) {
    boot_fresh(true);
    /* Install 5 modules across ~70 sectors, delete #0 and #2 to create holes
     * that force overlapping slide-down moves with move journals! */
    modfile_t m0 = make_mod("m0", 10000u, 2000u, 200u, 64u, true,  false, 11u, 0u,  0u, 0u); /* 3 sec */
    modfile_t m1 = make_mod("m1", 32000u, 8000u, 400u, 64u, false, true,  22u, 19u, 0u, 0u); /* 10 sec, overlaps! */
    modfile_t m2 = make_mod("m2", 14000u, 2000u, 200u, 64u, true,  false, 33u, 0u,  0u, 0u); /* 4 sec */
    modfile_t m3 = make_mod("m3", 36000u, 8000u, 400u, 64u, true,  true,  44u, 0u,  0u, 0u); /* 11 sec, overlaps! */
    modfile_t m4 = make_mod("m4", 20000u, 4000u, 300u, 64u, false, false, 55u, 13u, 0u, 0u); /* 6 sec */

    CHECK(pex_install_mem(m0.p, m0.n, 0) >= 0, "install m0");
    CHECK(pex_install_mem(m1.p, m1.n, 0) >= 0, "install m1");
    CHECK(pex_install_mem(m2.p, m2.n, 0) >= 0, "install m2");
    CHECK(pex_install_mem(m3.p, m3.n, 0) >= 0, "install m3");
    CHECK(pex_install_mem(m4.p, m4.n, 0) >= 0, "install m4");

    CHECK(pex_uninstall("m0") == PEX_OK, "uninstall m0");
    CHECK(pex_uninstall("m2") == PEX_OK, "uninstall m2");

    pex_xip_stats_t before;
    pex_xip_stats(&before);
    CHECK(before.largest < before.free, "expected fragmented partition (largest=%u free=%u)",
          before.largest, before.free);

    /* begin() must do 0 erases and 0 progs */
    reset_step_counters();
    int rc = pex_xip_compact_begin();
    CHECK(rc == PEX_EPENDING, "compact_begin rc=%d", rc);
    CHECK(pex_xip_compact_busy(), "compact_busy must be true");
    CHECK(s_step_erases == 0 && s_step_progs == 0,
          "compact_begin wrote flash (%u/%u)", s_step_erases, s_step_progs);
    /* Concurrent install/uninstall refused while compacting */
    CHECK(pex_uninstall("m1") == PEX_EBUSY, "uninstall must be EBUSY during compact");
    CHECK(pex_install_begin(0) == NULL, "install_begin must be NULL during compact");

    uint32_t bt_polls = 0, steps = 0, max_e = 0, max_p = 0;
    while (rc == PEX_EPENDING) {
        bt_polls++;
        reset_step_counters();
        rc = pex_xip_compact_step();
        steps++;
        if (s_step_erases > max_e) { max_e = s_step_erases; }
        if (s_step_progs > max_p) { max_p = s_step_progs; }
        CHECK(s_step_erases <= 1u, "compact step %u: erases=%u (> 1!)", steps, s_step_erases);
        CHECK(s_step_progs <= 1u, "compact step %u: progs=%u (> 1!)", steps, s_step_progs);
        if (steps > 500u) { CHECK(false, "compact loop runaway"); break; }
    }
    CHECK(rc == 3, "expected 3 files moved (m1,m3,m4), got %d (%s)", rc, pex_errmsg());
    CHECK(!pex_xip_compact_busy(), "compact_busy must be false after finish");
    CHECK(bt_polls >= 27u, "bt_polls=%u too low for 27 moved sectors", bt_polls);

    pex_xip_stats_t after;
    pex_xip_stats(&after);
    CHECK(after.largest == after.free && after.free == before.free,
          "after compact: largest=%u free=%u (before=%u)", after.largest, after.free, before.free);

    /* Verify all 3 remaining modules survived byte-for-byte */
    modfile_t *kept[3] = { &m1, &m3, &m4 };
    for (int i = 0; i < 3; i++) {
        CHECK(pex_xip_verify(kept[i]->name) == PEX_OK, "verify %s after compact: %s",
              kept[i]->name, pex_errmsg());
        pex_installed_t in;
        CHECK(pex_installed_find(kept[i]->name, &in) >= 0, "find %s", kept[i]->name);
        if (in.flags & PEX_F_PIC) {
            CHECK(memcmp(s_flash + in.offset, kept[i]->p, kept[i]->n) == 0,
                  "PIC %s bytes corrupted by compact", kept[i]->name);
        }
        int err = 0;
        pex_mod_t *lm = pex_load_installed(kept[i]->name, NULL, &err);
        CHECK(lm != NULL, "load %s after compact: %d %s", kept[i]->name, err, pex_errmsg());
        if (lm) { CHECK(pex_unload(lm) == PEX_OK, "unload %s", kept[i]->name); }
    }
    printf("  [PASS] %-28s moved %d files in %u steps (%u bt_polls), max %u erase / %u prog per step\n",
           "incremental_compaction", rc, steps, bt_polls, max_e, max_p);

    /* B2: Cooperative install triggering automatic incremental compaction! */
    /* Partition currently has m1(10) + m3(11) + m4(6) = 27 sectors used of 126 data sectors.
     * Fill near capacity, delete m1(10) and m4(6), leave a large filler in the tail so
     * largest < need <= free, then cooperatively install a module that forces compaction. */
    modfile_t big_fill = make_mod("fill", 320000u, 20000u, 400u, 64u, true, false, 66u, 0u, 0u, 0u); /* ~84 sec */
    CHECK(pex_install_mem(big_fill.p, big_fill.n, 0) >= 0, "install fill: %s", pex_errmsg());
    CHECK(pex_uninstall("m1") == PEX_OK, "uninstall m1");
    CHECK(pex_uninstall("m4") == PEX_OK, "uninstall m4");

    pex_xip_stats_t frag;
    pex_xip_stats(&frag);
    uint32_t target_sz = frag.largest + 8192u;
    CHECK(frag.free >= target_sz && frag.largest < target_sz,
          "frag setup failed: largest=%u free=%u target=%u", frag.largest, frag.free, target_sz);
    CHECK(pex_xip_needs_compact(target_sz), "pex_xip_needs_compact must be true");

    modfile_t newcomer = make_mod("newcomer", target_sz - 2048u, 512u, 256u, 64u,
                                  false, true, 77u, 11u, 0u, 0u);
    CHECK(pex_xip_needs_compact(newcomer.n), "newcomer needs compact");

    coop_inst_t ci;
    reset_step_counters();
    rc = coop_install_begin(&ci, newcomer.p, newcomer.n);
    CHECK(rc == PEX_EPENDING && s_step_erases == 0 && s_step_progs == 0,
          "frag coop begin rc=%d ops=%u/%u", rc, s_step_erases, s_step_progs);
    bt_polls = 0;
    steps = 0;
    max_e = 0;
    max_p = 0;
    s_verify_calls = 0;
    while (rc == PEX_EPENDING) {
        bt_polls++;
        reset_step_counters();
        rc = coop_install_step(&ci);
        steps++;
        if (s_step_erases > max_e) { max_e = s_step_erases; }
        if (s_step_progs > max_p) { max_p = s_step_progs; }
        CHECK(s_step_erases <= 1u, "frag-install step %u: erases=%u (> 1!)", steps, s_step_erases);
        CHECK(s_step_progs <= 1u, "frag-install step %u: progs=%u (> 1!)", steps, s_step_progs);
        if (steps > 1000u) { CHECK(false, "frag-install loop runaway"); break; }
    }
    CHECK(rc >= 0, "frag coop install failed: %d %s", rc, pex_errmsg());
    CHECK(ci.compacted, "expected automatic incremental compaction to run");
    CHECK(s_verify_calls == 1u, "frag coop install verify calls=%u", s_verify_calls);
    CHECK(pex_xip_verify("newcomer") == PEX_OK, "newcomer verify failed: %s", pex_errmsg());
    CHECK(pex_xip_verify("m3") == PEX_OK, "m3 verify after auto-compact failed: %s", pex_errmsg());
    CHECK(pex_xip_verify("fill") == PEX_OK, "fill verify after auto-compact failed: %s", pex_errmsg());
    printf("  [PASS] %-28s auto-compacted + installed in %u steps (%u bt_polls), max %u/%u per step\n",
           "frag_coop_install", steps, bt_polls, max_e, max_p);

    free(m0.p); free(m1.p); free(m2.p); free(m3.p); free(m4.p);
    free(big_fill.p); free(newcomer.p);
}

/* ---- Test C: Taskless BLE PEX module pex_stop() cleanup -------------------- */
static void test_taskless_ble_stop(void) {
    boot_fresh(true);
    /* Build a minimal valid module with PEX_F_APP and non-zero entry offset (Thumb bit set). */
    modfile_t ble_mod = make_mod("ble_periph", 256u, 64u, 64u, 64u, true, false, 901u, 0u,
                                 PEX_F_APP, 1u);

    /* C1: Taskless BLE module stays RUNNING -> pex_stop() runs PEX_APP_STOP + on_stop() */
    s_mod_behavior = MOD_BEHAVIOR_TASKLESS_BLE;
    s_init_calls = s_run_calls = s_stop_calls = s_deinit_calls = s_on_stop_calls = 0;
    s_gatt_services_active = s_bt_listeners_active = 0;

    int err = 0;
    pex_mod_t *m = pex_load_mem(ble_mod.p, ble_mod.n, NULL, &err);
    CHECK(m != NULL && err == PEX_OK, "load ble_periph failed: %d %s", err, pex_errmsg());
    CHECK(s_init_calls == 1, "expected 1 PEX_INIT, got %d", s_init_calls);

    int rc = pex_start(m, NULL);
    CHECK(rc == PEX_OK, "pex_start ble_periph failed: %d %s", rc, pex_errmsg());
    CHECK(s_run_calls == 1, "expected 1 PEX_APP_RUN, got %d", s_run_calls);

    pex_info_t inf;
    pex_info(m, &inf);
    CHECK(inf.tasks == 0, "ble_periph must have 0 tasks, got %d", inf.tasks);
    CHECK(inf.state == PEX_ST_RUNNING,
          "taskless BLE module must stay PEX_ST_RUNNING (got %s), not premature PEX_ST_EXITED!",
          pex_state_name(inf.state));
    CHECK(s_gatt_services_active == 2 && s_bt_listeners_active == 1,
          "expected active GATT services & BT listener");

    /* Starting again while already running must be refused */
    CHECK(pex_start(m, NULL) == PEX_ESTATE, "duplicate pex_start on running taskless app must fail");

    /* Stopping must invoke BOTH PEX_APP_STOP and on_stop(m) even with 0 tasks! */
    rc = pex_stop(m);
    CHECK(rc == PEX_OK, "pex_stop ble_periph failed: %d", rc);
    pex_info(m, &inf);
    CHECK(s_stop_calls == 1, "pex_stop MUST invoke PEX_APP_STOP for taskless module (got %d)", s_stop_calls);
    CHECK(s_on_stop_calls == 1, "pex_stop MUST invoke on_stop(m) for taskless module (got %d)", s_on_stop_calls);
    CHECK(s_gatt_services_active == 0 && s_bt_listeners_active == 0,
          "on_stop(m) must clear GATT services & BT listeners");
    CHECK(inf.state == PEX_ST_STOPPED, "expected PEX_ST_STOPPED, got %s", pex_state_name(inf.state));

    /* Second pex_stop() is a clean idempotent no-op */
    CHECK(pex_stop(m) == PEX_OK && s_stop_calls == 1 && s_on_stop_calls == 1,
          "second pex_stop must be idempotent");
    CHECK(pex_unload(m) == PEX_OK && s_deinit_calls == 1, "unload ble_periph failed");

    /* C2: Explicit pex_app_exit() during PEX_APP_RUN still transitions to PEX_ST_EXITED */
    s_mod_behavior = MOD_BEHAVIOR_EXPLICIT_EXIT;
    s_init_calls = s_run_calls = s_stop_calls = s_on_stop_calls = 0;
    m = pex_load_mem(ble_mod.p, ble_mod.n, NULL, &err);
    CHECK(m != NULL && pex_start(m, NULL) == PEX_OK, "explicit exit start failed");
    pex_info(m, &inf);
    CHECK(inf.state == PEX_ST_EXITED, "explicit pex_app_exit must be PEX_ST_EXITED (got %s)",
          pex_state_name(inf.state));
    CHECK(pex_unload(m) == PEX_OK, "unload explicit exit module");

    /* C3: Traditional task-based module still transitions RUNNING -> EXITED when tasks end */
    s_mod_behavior = MOD_BEHAVIOR_WITH_TASK;
    s_task_ran = 0;
    m = pex_load_mem(ble_mod.p, ble_mod.n, NULL, &err);
    CHECK(m != NULL && pex_start(m, NULL) == PEX_OK, "tasked app start failed");
    pex_info(m, &inf);
    CHECK(inf.state == PEX_ST_RUNNING && inf.tasks == 1, "tasked app state=%s tasks=%d",
          pex_state_name(inf.state), inf.tasks);
    pex_poll();
    pex_info(m, &inf);
    CHECK(s_task_ran == 1 && inf.tasks == 0 && inf.state == PEX_ST_EXITED,
          "tasked app after completion: ran=%d tasks=%d state=%s",
          s_task_ran, inf.tasks, pex_state_name(inf.state));
    CHECK(pex_unload(m) == PEX_OK, "unload tasked app");

    s_mod_behavior = MOD_BEHAVIOR_NONE;
    printf("  [PASS] %-28s taskless BLE stop runs PEX_APP_STOP + on_stop; exit & tasked unchanged\n",
           "taskless_ble_stop");
    free(ble_mod.p);
}

int main(void) {
    printf("pex_coop_install_test:\n");
    test_coop_install_budget("coop_install_140k_pic", true);
    test_coop_install_budget("coop_install_140k_reloc", false);
    test_sync_install_single_verify();
    test_incremental_compaction();
    test_taskless_ble_stop();

    printf("pex_coop_install_test: %d/%d checks passed\n", g_checks - g_fails, g_checks);
    return g_fails != 0 ? 1 : 0;
}
