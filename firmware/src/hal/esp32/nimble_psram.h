// Copied from CrossPoint scripts/s3_nimble_psram.h (MIT; see NOTICE). Force-included on the x4c command line.
//
// Boards with PSRAM (BOARD_HAS_PSRAM): NimBLE's host (mbuf and HCI pools, connection and GATT structures)
// allocated from PSRAM instead of internal RAM. CrossPoint measured on an X4 Pro: the stack takes 46,508 B of
// internal RAM instead of 68,152 B. The controller (libbtdm) and the task stacks stay in internal RAM.
//
// Included with -include, so it lands after the prebuilt sdkconfig.h, which sets
// CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL; the host source is compiled here, so the change takes effect.
#pragma once
#ifdef BOARD_HAS_PSRAM
#include <sdkconfig.h>

#undef CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_INTERNAL
#define CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL 1
#define SHIPWRIGHT_BLE_STACK_IN_PSRAM 1
#endif
