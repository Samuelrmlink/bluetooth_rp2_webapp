#pragma once

#include <pebble.h>

#ifndef _PBL_API_EXISTS_ble_central_open_with_count
#include "ble_central.h"
#endif

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO) || defined(PBL_PLATFORM_FLINT)
#define PUI_HAS_BLE_CENTRAL 1
#else
#define PUI_HAS_BLE_CENTRAL 0
#endif
