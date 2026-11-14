// The `ship.*` and `ui.*` Lua API, api level 1 (plan 3.1, Phase 4 task 4B). One ship at a time, bound to a lua::vm::Vm.
//
// A ship file defines callbacks on the global `ship` (launch, press, pulse, render, dock). The engine calls them with a
// fresh instruction budget each; an error (including a budget stop) latches `failed()` and the ship is never called
// again: the screen shows the message and line. `ship.render(ui)` fills a ui::DisplayList through `ui.*`.
//
// Behaviour notes the plan leaves open (decided here, documented in the ship-api reference):
//  - ship.date().wday is 1..7 with Sunday = 1 (the Lua os.date convention).
//  - ship.fetch returns `status, data, nil` on any HTTP status, and `nil, nil, err` when the request itself failed.
//  - ship.stash keys are 1..32 characters of [A-Za-z0-9_-]; bad keys raise.
//  - ship.account() is false until the Connections work (8B).
//  - ship.fetch(url, {pick=..}) returns `status, table, nil` (JSON decoded; null keys vanish); {rows="a.b", each=fn} calls
//    fn(row_table) per array element and returns `status, count, nil` (fn returning false stops). Non-2xx with pick/rows
//    returns `status, nil, nil`; unparsable JSON gives `status, nil, "bad json"`. Integers stay 64-bit Lua integers.
// Portable: hal/* and portable modules only. Files that include Lua headers include <climits> first.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "lua/vm.h"
#include "sys/timeutil.h"
#include "ui/dl.h"

namespace lua::api {

enum class Refresh : uint8_t { None, Fast, Clean };

// Opens a fresh VM, defines `ship` and `ui`, loads and runs the ship file at card path `path`, then calls
// ship.launch(). False: error() holds the message (the VM stays open so the screen can show it). Closes any previous ship.
bool open(const char* path);
// Seed applied with math.randomseed(n) right after the libraries open, before the ship chunk and launch() run, for every
// later open(). Host tools (sim, lint) use it for byte-identical runs; the device never calls it (Lua seeds itself).
void set_seed(int64_t seed);
void close();                    // frees the VM and every byte of the Lua heap
bool active();                   // a VM is open
bool failed();                   // a load or callback error stopped the ship
const char* error();             // message with chunk name and line, "" when none
const char* ship_id();           // basename without ".lua", sanitised: names /data/ships/<id>/
vm::Vm& vm();                    // test and engine access

// Callbacks. Each returns false when the ship is stopped (now or earlier); a missing optional callback is success.
bool press(const char* key, bool held);  // key: "up" "down" "left" "right" "ok"
bool pulse();
bool dock();
bool render(ui::DisplayList& dl);        // dl is cleared by the caller; ui.* appends to it for this call only
// ship.later queue: run_later() runs the functions queued so far (functions they queue wait for the next call).
bool has_later();
bool run_later();

// Pulse timer. every_ms() is the clamped interval (0 = off). pulse_due() is true once per elapsed interval.
uint32_t every_ms();
bool pulse_due(uint32_t now_ms);

// Requests made by the ship, consumed by the screen.
bool exit_requested();
Refresh take_refresh();                  // ship.refresh hint for the next paint; resets to None
bool take_link(char* name, size_t cap);  // ship.link(name) request (press/later only)

void set_tz(const timeutil::Tz& tz);     // for ship.date
// Wi-Fi auto-join hook for ship.fetch (apps/ owns the saved networks). nullptr = none (host tests): fetch goes straight on.
void set_autojoin(bool (*fn)());
// Receives every ship.log()/print() line. Default: the rolling /log.txt. nullptr restores the default.
void set_log_sink(vm::PrintSink sink, void* ctx);

}  // namespace lua::api
