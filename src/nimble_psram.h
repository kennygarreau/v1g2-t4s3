#pragma once

// Force-included into every compiled file (build_flags: -include .../nimble_psram.h).
//
// Puts NimBLE host allocations (msys mbuf pools, HCI transport buffers, GATT tables) in PSRAM.
// NimBLE-Arduino's nimconfig.h selects PSRAM when CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL is
// defined, but it first includes the framework's sdkconfig.h, which on Arduino 3.x defines
// CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL, and the allocator checks INTERNAL first.
// sdkconfig.h is #pragma once, so including it here first and swapping the setting makes the
// later include a no-op. The Bluetooth controller's own memory stays internal either way.

#include "sdkconfig.h"
#undef CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL
#undef CONFIG_NIMBLE_MEM_ALLOC_MODE_INTERNAL
#define CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL 1
