#include "pex_host.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "board.h"
#include "esp_cache.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"

#include "ble_pex.h"
#include "esp_heap_caps.h"
#include "pex_esp_groups.h"
#include "pex/pex_scan_sched.h"
#include "fs_lfs.h"
#include "http_api.h"
#include "launch_esp.h"
#include "ota/ota_pubkey.h"
#include "pex_rt.h"
#include "wifi_sta.h"

extern const pex_group_t pex_group_bt;

static const char *TAG = "pex";
/* Internal DRAM from the heap, sized by CONFIG_BTGW_PEX_POOL_KB per board.
 * Executable only because CONFIG_ESP_SYSTEM_MEMPROT is off: the IDRAM split
 * would refuse instruction fetch from it. c5/c6 modules always run from a
 * RAM copy (medany code reaches .data PC-relative), so the anker module needs
 * its image plus bss here. */
static uint8_t *pool;
static const esp_partition_t *pex_part;
static const void *pex_map;
static esp_partition_mmap_handle_t pex_mmap;
static SemaphoreHandle_t mu;
static bool up;
static bool s_fault_seen;
static uint32_t s_fault_pc;
static uint32_t s_fault_off;
static char s_fault_name[24];

static void emit_pex_changed(const char *reason, const char *name) {
    char buf[96];
    if (name && name[0]) {
        snprintf(buf, sizeof buf, "{\"reason\":\"%s\",\"name\":\"%.32s\"}", reason, name);
    } else {
        snprintf(buf, sizeof buf, "{\"reason\":\"%s\"}", reason);
    }
    http_api_emit("pex.changed", buf);
}

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_bool(const char *json, const char *path, int *out);
int pex_json_len(const char *json, const char *path);
int pex_json_int(const char *json, const char *path, int64_t *out);

uint32_t pex_port_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
uint64_t pex_port_us(void) { return (uint64_t)esp_timer_get_time(); }
void pex_port_log(int level, const char *line) {
    int l = level >= 3 ? ESP_LOG_ERROR : level == 2 ? ESP_LOG_WARN : ESP_LOG_INFO;
    ESP_LOG_LEVEL(l, "pex", "%s", line);
}
void pex_port_code_sync(void *p, uint32_t n) {
    if (p && n) {
        esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_TYPE_DATA | ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_TYPE_INST | ESP_CACHE_MSYNC_FLAG_INVALIDATE | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    }
    asm volatile("fence.i" ::: "memory");
}
int pex_port_stack_bounds(uintptr_t *lo, uintptr_t *hi) { (void)lo; (void)hi; return 0; }
void pex_port_slice_arm(uint32_t ms) { (void)ms; }
void pex_port_slice_disarm(void) {}

static int fl_erase(void *ctx, uint32_t off) {
    (void)ctx;
    return esp_partition_erase_range(pex_part, off, 4096) == ESP_OK ? 0 : -1;
}
static int fl_prog(void *ctx, uint32_t off, const void *src, uint32_t n) {
    (void)ctx;
    return esp_partition_write(pex_part, off, src, n) == ESP_OK ? 0 : -1;
}

static int pex_verify(uint16_t alg, uint16_t key_id, const uint8_t digest[32], const uint8_t *sig, uint32_t sig_len) {
    (void)key_id;
    if (alg != 1 || !sig || sig_len != 64) return PEX_ESIG;
    uint8_t raw[65] = { 0x04 };
    memcpy(raw + 1, OTA_PUBKEY, 64);
    if (psa_crypto_init() != PSA_SUCCESS) return PEX_ESIG;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    mbedtls_svc_key_id_t key = 0;
    if (psa_import_key(&attr, raw, sizeof raw, &key) != PSA_SUCCESS) return PEX_ESIG;
    psa_status_t st = psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), digest, 32, sig, 64);
    psa_destroy_key(key);
    return st == PSA_SUCCESS ? 0 : PEX_ESIG;
}

void pex_host_lock(void) { if (mu) xSemaphoreTakeRecursive(mu, portMAX_DELAY); }
void pex_host_unlock(void) { if (mu) xSemaphoreGiveRecursive(mu); }

static int launch_cb_start_pex(const char *name);
static int launch_cb_stop_unload_pex(const char *name);
static bool launch_cb_is_loaded_pex(const char *name);

void pex_host_init(void) {
    mu = xSemaphoreCreateRecursiveMutex();
    pex_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "pex");
    static pex_flash_t flash;
    const pex_flash_t *fp = NULL;
    if (pex_part && esp_partition_mmap(pex_part, 0, pex_part->size, ESP_PARTITION_MMAP_DATA, &pex_map, &pex_mmap) == ESP_OK) {
        flash.size = pex_part->size;
        flash.exec_base = (uintptr_t)pex_map;
        flash.read_base = (uintptr_t)pex_map;
        flash.erase = fl_erase;
        flash.prog = fl_prog;
        fp = &flash;
        ESP_LOGI(TAG, "partition %u bytes", (unsigned)pex_part->size);
    } else {
        ESP_LOGW(TAG, "no PEX partition; install is unavailable");
    }
    size_t pool_size = (size_t)CONFIG_BTGW_PEX_POOL_KB * 1024;
    pool = NULL;
#if CONFIG_BTGW_PEX_POOL_IN_PSRAM
    pool = heap_caps_aligned_alloc(8, pool_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pool) ESP_LOGI(TAG, "PEX pool %u KB in PSRAM at %p", (unsigned)CONFIG_BTGW_PEX_POOL_KB, pool);
#endif
    if (!pool) pool = heap_caps_aligned_alloc(8, pool_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!pool) {
        ESP_LOGE(TAG, "no %u KB for the PEX pool (largest free %u)", (unsigned)CONFIG_BTGW_PEX_POOL_KB,
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        return;
    }
    pex_config_t c = {
        .pool = pool, .pool_size = pool_size,
        .policy = PEX_POLICY_ALLOW_UNSIGNED,
        .verify = pex_verify, .host_name = BTGW_BOARD, .flash = fp,
        .on_unload = pex_esp_unload,
        .on_stop = pex_esp_stop,
    };
    if (pex_init(&c) != PEX_OK) {
        ESP_LOGE(TAG, "pex_init failed: %s", pex_errmsg());
        return;
    }
    if (pex_register_group(&pex_group_bt) != PEX_OK) {
        ESP_LOGE(TAG, "bt group: %s", pex_errmsg());
    }
    pex_esp_groups_register();
    ble_pex_start();
    up = true;
    const launch_esp_ops_t lops = {
        .start_pex = launch_cb_start_pex,
        .stop_unload_pex = launch_cb_stop_unload_pex,
        .is_loaded_pex = launch_cb_is_loaded_pex,
        .wifi_link_up = wifi_sta_link_up,
    };
    launch_esp_init(&lops);
}

/* ---- launch.json (delegated to launch_esp.c) ------------------------------ */
static int load_installed_or_file(const char *name);

static int launch_cb_start_pex(const char *name) {
    if (!up || !name || !name[0]) return PEX_EINVAL;
    pex_host_lock();
    int rc;
    pex_mod_t *m = pex_find(name);
    if (m) rc = pex_start(m, NULL);
    else rc = load_installed_or_file(name);
    pex_host_unlock();
    if (rc == PEX_OK) emit_pex_changed("start", name);
    return rc;
}

static int launch_cb_stop_unload_pex(const char *name) {
    if (!up || !name || !name[0]) return PEX_EINVAL;
    pex_host_lock();
    pex_mod_t *m = pex_find(name);
    int rc = PEX_OK;
    if (m) {
        (void)pex_stop(m);
        rc = pex_unload(m);
    }
    pex_host_unlock();
    if (m && rc == PEX_OK) emit_pex_changed("unload", name);
    return rc;
}

static bool launch_cb_is_loaded_pex(const char *name) {
    if (!up || !name || !name[0]) return false;
    pex_host_lock();
    bool loaded = pex_find(name) != NULL;
    pex_host_unlock();
    return loaded;
}

void pex_host_poll(void) {
    if (!up) return;
    bool new_fault = false;
    char fname[24] = "";
    pex_host_lock();
    pex_poll();
    pex_scan_sched_apply();
    ble_pex_poll();
#if CONFIG_BTGW_PEX_USB
    pex_esp_usb_poll();
#endif
    const pex_fault_t *f = pex_last_fault();
    if (f && f->valid) {
        if (!s_fault_seen || f->pc != s_fault_pc || f->offset != s_fault_off ||
            strcmp(f->name, s_fault_name) != 0) {
            s_fault_seen = true;
            s_fault_pc = f->pc;
            s_fault_off = f->offset;
            snprintf(s_fault_name, sizeof s_fault_name, "%s", f->name);
            snprintf(fname, sizeof fname, "%s", f->name);
            new_fault = true;
        }
    }
    pex_host_unlock();
    if (new_fault) emit_pex_changed("fault", fname);
    launch_esp_poll();
}

void launch_now(void) { launch_esp_now(); }

int launch_status_json(char *dst, size_t cap) {
    launch_esp_status_json(dst, cap);
    return 0;
}

int launch_set_json(const char *frame, char *dst, size_t cap, const char **err) {
    return launch_esp_set_json(frame, dst, cap, err);
}

static int load_from_path(const char *path, const char *name, bool start, int *err);

static int file_read(void *ctx, uint32_t off, void *dst, uint32_t n) {
    return fs_pread(*(fs_rd_t **)ctx, off, dst, n);
}

/* Installed copy first, then pex/<name>.<arch>.pex. Starts it. */
static int load_installed_or_file(const char *name) {
    int err = 0;
    pex_load_opts_t opt = { .name = name };
    pex_mod_t *m = pex_load_installed(name, &opt, &err);
    if (!m) {
        char path[64];
        snprintf(path, sizeof path, "pex/%s." BTGW_PEX_ARCH ".pex", name);
        if (load_from_path(path, name, true, &err)) return err ? err : PEX_EIO;
        return PEX_OK;
    }
    return pex_start(m, NULL);
}

static int load_from_path(const char *path, const char *name, bool start, int *err) {
    uint32_t sz = 0;
    fs_rd_t *rd = fs_open_read(path, &sz);
    if (!rd) { *err = PEX_ENOENT; pex_seterr(PEX_ENOENT, "%s not found", path); return -1; }
    fs_rd_t *slot = rd;
    pex_reader_t reader = { file_read, &slot, sz };
    pex_load_opts_t opt = { .name = name && name[0] ? name : NULL };
    pex_mod_t *m = pex_load(&reader, &opt, err);
    fs_close_read(rd);
    if (!m) return -1;
    if (start) {
        int rc = pex_start(m, NULL);
        if (rc != PEX_OK) { *err = rc; return -1; }
    }
    return 0;
}

static int op_load(const char *frame, char *dst, size_t cap, const char **err) {
    char name[24] = "", path[96] = "";
    int ram = 0;
    pex_json_str(frame, "params.name", name, sizeof name);
    pex_json_str(frame, "params.path", path, sizeof path);
    pex_json_bool(frame, "params.ram", &ram);
    int lerr = 0;
    if (!path[0]) {
        if (!name[0]) { *err = "need \"name\" or \"path\""; return -1; }
        if (!ram) {
            pex_load_opts_t opt = { .name = name };
            pex_mod_t *m = pex_load_installed(name, &opt, &lerr);
            if (m) {
                snprintf(dst, cap, "{\"loaded\":true,\"name\":\"%s\"}", pex_name(m));
                emit_pex_changed("load", pex_name(m));
                return 0;
            }
            if (lerr != PEX_ENOENT && lerr != PEX_ENOTSUP) {
                *err = pex_errmsg();
                return -1;
            }
        }
        snprintf(path, sizeof path, "pex/%s." BTGW_PEX_ARCH ".pex", name);
    }
    if (load_from_path(path, name, false, &lerr)) {
        *err = pex_errmsg();
        return -1;
    }
    snprintf(dst, cap, "{\"loaded\":true,\"name\":\"%s\"}", name[0] ? name : path);
    emit_pex_changed("load", name[0] ? name : path);
    return 0;
}

int pex_host_op(const char *op, const char *frame, char *dst, size_t cap, const char **err) {
    if (!up) { *err = "pex is not up"; return -1; }
    pex_host_lock();
    int rc = 0;
    if (!strcmp(op, "pex.list")) {
        pex_mem_stats_t ps = { 0 };
        pex_pool_stats(&ps);
        pex_xip_stats_t st;
        char xs[200] = "null";
        if (pex_xip_stats(&st) == PEX_OK) {
            snprintf(xs, sizeof xs, "{\"size\":%lu,\"free\":%lu,\"largest\":%lu,\"modules\":%lu,\"rw_area\":%lu,\"rw_room\":%lu,\"flash_ops\":0}",
                     (unsigned long)st.size, (unsigned long)st.free, (unsigned long)st.largest,
                     (unsigned long)st.entries, (unsigned long)st.rw_area, (unsigned long)st.rw_room);
        }
        int n = snprintf(dst, cap,
            "{\"runtime\":\"%s\",\"api\":\"%d.%d\",\"arch\":\"" BTGW_PEX_ARCH "\",\"up\":true,\"policy\":\"%s\","
            "\"pool\":{\"size\":%lu,\"free\":%lu,\"largest\":%lu,\"configured_kb\":%d,\"static\":false},"
            "\"xip\":%s,\"c_heap_free\":0,\"c_heap_top\":0,\"prev_fault\":null,\"modules\":",
            PEX_RT_VERSION, PEX_API_MAJOR, PEX_API_MINOR,
            (pex_get_policy() & PEX_POLICY_ALLOW_UNSIGNED) ? "UNSIGNED ALLOWED (development)" : "signed-only",
            (unsigned long)ps.pool_size, (unsigned long)ps.pool_free, (unsigned long)ps.pool_largest,
            CONFIG_BTGW_PEX_POOL_KB, xs);
        int k = pex_list_json(dst + n, cap - (size_t)n - 2);
        if (k < 0) { *err = "list too large"; rc = -1; }
        else snprintf(dst + n + k, cap - (size_t)(n + k), "}");
    } else if (!strcmp(op, "pex.installed")) {
        if (pex_installed_json(dst, cap) < 0) { *err = "installed list too large"; rc = -1; }
    } else if (!strcmp(op, "pex.files")) {
        if (fs_list_json("pex", dst, cap) < 0) snprintf(dst, cap, "{\"dir\":\"pex\",\"files\":[]}");
    } else if (!strcmp(op, "pex.info") || !strcmp(op, "pex.stop") || !strcmp(op, "pex.unload") ||
               !strcmp(op, "pex.start") || !strcmp(op, "pex.run")) {
        char name[24];
        if (!pex_json_str(frame, "params.name", name, sizeof name)) { *err = "need \"name\""; rc = -1; }
        else {
            pex_mod_t *m = pex_find(name);
            if (!m) { *err = "not loaded"; rc = -1; }
            else if (!strcmp(op, "pex.info")) {
                if (pex_info_json(m, dst, cap) < 0) { *err = "info too large"; rc = -1; }
            } else if (!strcmp(op, "pex.stop")) {
                int e = pex_stop(m);
                if (e) { *err = pex_errmsg(); rc = -1; }
                else { snprintf(dst, cap, "{\"stopped\":true}"); emit_pex_changed("stop", name); }
            } else if (!strcmp(op, "pex.unload")) {
                int e = pex_unload(m);
                if (e) { *err = pex_errmsg(); rc = -1; }
                else { snprintf(dst, cap, "{\"unloaded\":true}"); emit_pex_changed("unload", name); }
            } else {
                char cfg[512] = "";
                const char *cfgp = NULL;
                if (pex_json_str(frame, "params.cfg", cfg, sizeof cfg)) cfgp = cfg;
                int e = pex_start(m, cfgp);
                if (e) { *err = pex_errmsg(); rc = -1; }
                else { snprintf(dst, cap, "{\"started\":true}"); emit_pex_changed("start", name); }
            }
        }
    } else if (!strcmp(op, "pex.load")) {
        rc = op_load(frame, dst, cap, err);
    } else if (!strcmp(op, "pex.install")) {
        char name[24] = "", path[96] = "";
        pex_json_str(frame, "params.name", name, sizeof name);
        pex_json_str(frame, "params.path", path, sizeof path);
        if (!path[0] && name[0]) snprintf(path, sizeof path, "pex/%s." BTGW_PEX_ARCH ".pex", name);
        uint32_t sz = 0;
        fs_rd_t *rd = path[0] ? fs_open_read(path, &sz) : NULL;
        if (!rd) { *err = "not found"; rc = -1; }
        else {
            fs_rd_t *slot = rd;
            pex_reader_t reader = { file_read, &slot, sz };
            int slotn = pex_install(&reader, 0);
            fs_close_read(rd);
            if (slotn < 0) { *err = pex_errmsg(); rc = -1; }
            else {
                snprintf(dst, cap, "{\"installed\":true,\"slot\":%d}", slotn);
                emit_pex_changed("install", name[0] ? name : NULL);
            }
        }
    } else if (!strcmp(op, "pex.uninstall") || !strcmp(op, "pex.verify")) {
        char name[24];
        if (!pex_json_str(frame, "params.name", name, sizeof name)) { *err = "need \"name\""; rc = -1; }
        else if (!strcmp(op, "pex.uninstall")) {
            int e = pex_uninstall(name);
            if (e) { *err = pex_errmsg(); rc = -1; }
            else { snprintf(dst, cap, "{\"uninstalled\":true}"); emit_pex_changed("uninstall", name); }
        } else {
            int e = pex_xip_verify(name);
            if (e) { *err = pex_errmsg(); rc = -1; } else snprintf(dst, cap, "{\"ok\":true}");
        }
    } else if (!strcmp(op, "pex.compact")) {
        int e = pex_xip_compact();
        if (e < 0) { *err = pex_errmsg(); rc = -1; }
        else snprintf(dst, cap, "{\"moved\":%d}", e);
    } else if (!strcmp(op, "pex.call")) {
        char name[24], fn[40];
        if (!pex_json_str(frame, "params.name", name, sizeof name) || !pex_json_str(frame, "params.fn", fn, sizeof fn)) {
            *err = "need \"name\" and \"fn\""; rc = -1;
        } else {
            pex_mod_t *m = pex_find(name);
            uint32_t a = m ? pex_sym(m, fn) : 0;
            if (!a) { *err = "not found"; rc = -1; }
            else {
                int64_t v[4] = { 0 };
                for (int i = 0; i < 4; i++) {
                    char key[24];
                    snprintf(key, sizeof key, "params.args.%d", i);
                    pex_json_int(frame, key, &v[i]);
                }
                int32_t r = (int32_t)(uint32_t)pex_call(m, a, (uint32_t)v[0], (uint32_t)v[1], (uint32_t)v[2], (uint32_t)v[3]);
                snprintf(dst, cap, "{\"result\":%ld}", (long)r);
            }
        }
    } else if (!strcmp(op, "pex.faults")) {
        const pex_fault_t *f = pex_last_fault();
        if (f && f->valid) {
            snprintf(dst, cap, "{\"prev_boot\":null,\"last\":{\"name\":\"%s\",\"offset\":%lu,\"pc\":%lu,\"in_host\":%s,\"hang\":%s},\"skip\":null}",
                     f->name, (unsigned long)f->offset, (unsigned long)f->pc,
                     f->in_host ? "true" : "false", f->hang ? "true" : "false");
        } else {
            snprintf(dst, cap, "{\"prev_boot\":null,\"last\":null,\"skip\":null}");
        }
    } else if (!strcmp(op, "pex.radio")) {
        /* The shared scan scheduler's state, as on the RP2350. */
        if (pex_gw_bt_sched_json(dst, cap) < 0) { *err = "radio too large"; rc = -1; }
    } else if (!strcmp(op, "pex.radio_revoke")) {
        /* RP2350 shape: not_found when no slot is held (err_code maps "no quiet slot"). */
        if (pex_gw_bt_quiet_revoke() < 0) { *err = "no quiet slot"; rc = -1; }
        else snprintf(dst, cap, "{\"revoked\":true}");
    } else if (!strcmp(op, "pex.ops")) {
        size_t o = (size_t)snprintf(dst, cap, "{\"ops\":");
        o += pex_bus_ops_json(dst + o, cap - o);
        snprintf(dst + o, cap - o, "}");
    } else if (!strcmp(op, "pex.autostart")) {
        char buf[800];
        size_t got = 0;
        if (fs_read_file("cfg/pex_autostart.json", buf, sizeof buf - 1, &got) != 0) snprintf(dst, cap, "{\"modules\":[]}");
        else { buf[got] = 0; snprintf(dst, cap, "%s", buf); }
    } else {
        *err = "not supported on this image";
        rc = -1;
    }
    pex_host_unlock();
    return rc;
}
