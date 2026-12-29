/*
 * Weak host-test stubs for optional PEX APIs used by pex/modules/swd.
 * Compiled as a separate translation unit so individual test binaries
 * (swd_unit_test.c, swd_rp2_unit_test.c, swd_efr32_unit_test.c) can provide
 * strong overrides without redefinition errors.
 */
#include <string.h>
#include "pex.h"

__attribute__((weak)) int pex_ui_register(const char *id, const char *title, const char *entry) {
    (void)id; (void)title; (void)entry;
    return PEX_OK;
}

__attribute__((weak)) int pex_ui_unregister(const char *id) {
    (void)id;
    return PEX_OK;
}

__attribute__((weak)) int pex_fs_media(pex_fs_media_t *out) {
    if (out) {
        memset(out, 0, sizeof *out);
        out->lfs_ok = 1;
        out->lfs_free = 262144u;
        out->lfs_total = 524288u;
        strcpy(out->sd_state, "none");
    }
    return PEX_OK;
}

__attribute__((weak)) int pex_fs_mkdir(const char *path, pex_fs_cb cb, void *arg) {
    (void)path; (void)cb; (void)arg;
    return PEX_OK;
}

__attribute__((weak)) int pex_fs_remove(const char *path, pex_fs_cb cb, void *arg) {
    (void)path; (void)cb; (void)arg;
    return PEX_OK;
}

__attribute__((weak)) int pex_fs_write(int fd, const void *buf, size_t n, pex_fs_cb cb, void *arg) {
    (void)fd; (void)buf; (void)cb; (void)arg;
    return (int)n;
}

__attribute__((weak)) int64_t pex_sys_time(void) {
    return 0;
}

__attribute__((weak)) int pex_bus_declare_events(const pex_ev_desc_t *descs, uint32_t count) {
    (void)descs; (void)count;
    return PEX_OK;
}

__attribute__((weak)) uint64_t pex_bus_caller(void) {
    return 0u;
}

__attribute__((weak)) int32_t pex_bus_caller_id(void) {
    return 0;
}

__attribute__((weak)) int pex_bus_emit_to(uint64_t caller, int32_t rid,
                                          const char *topic, const char *json) {
    (void)caller; (void)rid;
    return pex_bus_emit(topic, json);
}

__attribute__((weak)) int pex_bus_has_subs(const char *topic) {
    (void)topic;
    return 1;
}
