#ifndef SWD_HOST_SHIM_H
#define SWD_HOST_SHIM_H
#include <string.h>
#define PEX_HOST_SIDE 1
#include "pex.h"
#undef PEX_EXPORT
#define PEX_EXPORT(fn)
#undef PEX_WEAK_IMPORT
#define PEX_WEAK_IMPORT(sym)
#undef pex_avail
#define pex_avail(sym) 1
__attribute__((weak)) int pex_gpio_swd_write_burst(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns,
                                                   uint8_t req, const uint32_t *words, uint32_t nwords) {
    (void)clk_pin; (void)io_pin; (void)half_ns; (void)req; (void)words; (void)nwords;
    return PEX_ENOTSUP;
}
__attribute__((weak)) int pex_psram_info(pex_psram_info_t *out) {
    if (out) { memset(out, 0, sizeof *out); }
    return PEX_OK;
}
__attribute__((weak)) int pex_psram_cache_stat(const char *name, pex_psram_cache_info_t *out) {
    (void)name; (void)out; return PEX_ENOTSUP;
}
__attribute__((weak)) int pex_psram_cache_list(uint32_t idx, pex_psram_cache_info_t *out) {
    (void)idx; (void)out; return PEX_ENOENT;
}
__attribute__((weak)) int pex_psram_cache_delete(const char *name) {
    (void)name; return PEX_ENOTSUP;
}
__attribute__((weak)) int pex_psram_cache_pin(const char *name, int pinned) {
    (void)name; (void)pinned; return PEX_ENOTSUP;
}
__attribute__((weak)) const void *pex_psram_cache_map(const char *name, uint32_t *size_out) {
    (void)name; (void)size_out; return NULL;
}
#endif
