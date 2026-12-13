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
#endif
