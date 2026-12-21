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
