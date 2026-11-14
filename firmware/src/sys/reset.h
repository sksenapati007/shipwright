// Factory reset (Settings > Reset). Two levels, both ending in a restart request that the shell honours:
//  - Settings: /data/settings.json (and its .tmp) and the display tuning in NVS namespace "sw_disp".
//    Wi-Fi networks and accounts (NVS "sw_sec") are kept.
//  - Everything: the above plus every key of "sw_sec" (saved Wi-Fi networks, account secrets).
// Never touched: books, ships and anything else on the card, and every NVS namespace that is not listed here (the
// boot counters in "sw" in particular: they are part of the rollback logic, S5). Portable: hal::kv / hal::fs only.
#pragma once

namespace sys {
namespace reset {

enum class Kind : unsigned char { Settings, Everything };

// Does the reset (idempotent) and asks for a restart.
void perform(Kind k);

// A plain restart request (leaving safe mode); nothing is erased.
void request_restart();
bool restart_requested();
void clear_request();

}  // namespace reset
}  // namespace sys
