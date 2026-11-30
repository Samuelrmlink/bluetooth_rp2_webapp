/* src/pex/pex_gw_codec.c needs only the PEX types and error codes from the
 * gateway's pex_gw.h. The real header pulls in the RP2350 API layer, so the
 * ESP-IDF image gives it this one, through -iquote for that file only. */
#include "pex_rt.h"
