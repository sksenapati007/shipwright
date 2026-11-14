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

// Shipwright peripheral-only build (plan 3.2 / 6B): central and observer roles are compiled out of the NimBLE host and
// the controller is limited to one connection. sdkconfig.h turns every role on; undefine and redefine here, in the one
// force-included header, so the NimBLE-Arduino sources see the reduced configuration. (The Arduino-side nimconfig.h
// takes these from sdkconfig.h when ESP_PLATFORM is defined.)
#include <sdkconfig.h>
#undef CONFIG_BT_NIMBLE_ROLE_CENTRAL
#define CONFIG_BT_NIMBLE_ROLE_CENTRAL 0
#undef CONFIG_BT_NIMBLE_ROLE_OBSERVER
#define CONFIG_BT_NIMBLE_ROLE_OBSERVER 0
// sdkconfig.h also aliases the old names (CONFIG_NIMBLE_ROLE_*) to the new ones, and nimconfig_rename.h turns an
// old name that is defined next to a new name that is 0 into an EMPTY definition (a preprocessor error). So the old
// names are removed, not set to 0.
#undef CONFIG_NIMBLE_ROLE_CENTRAL
#undef CONFIG_NIMBLE_ROLE_OBSERVER
#undef CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define CONFIG_BT_NIMBLE_MAX_CONNECTIONS 1
#undef CONFIG_NIMBLE_MAX_CONNECTIONS
#define CONFIG_NIMBLE_MAX_CONNECTIONS 1
