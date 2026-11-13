// Boot self-test verdict (plan 2.8 step 4). The probes are gathered by the caller (main.cpp); this is the
// pure decision. SD presence is deliberately not an input: a missing card never fails the self-test.
#pragma once
#include <stdint.h>

namespace sys::selftest {

constexpr uint32_t KEY_STUCK_MS = 5000;

struct Probes {
  bool panel_ok;           // panel probe/init succeeded
  bool first_refresh_ok;   // first refresh completed inside its deadline
  bool display_fault;      // a display fault is latched
  bool rtc_ok;             // BM8563 answers at 0x51
  bool gauge_ok;           // fuel gauge answers at 0x63
  uint8_t stuck_keys;      // hal::input::Bit mask of lines held low for KEY_STUCK_MS (Back already excluded by KeyWatch)
  uint32_t heap_internal;  // free internal heap
  uint32_t psram_free;
};

enum class Reason { None, Panel, Refresh, Rtc, Gauge, KeyStuck, Heap, Psram };

struct Verdict {
  bool pass;
  Reason reason;  // first failing probe, in the order above
  const char* text;  // short, stable string for the screen and sw.last_fail
};
Verdict evaluate(const Probes& p);

// Tracks how long each key line has been continuously pressed.
struct KeyWatch {
  uint32_t since[8];
  uint8_t prev;
  bool back_is_escape;  // Back is excluded while it is the escape key
  void reset(bool back_escape = true);
  // Feed the pressed mask and the current time; returns the mask of lines stuck for >= KEY_STUCK_MS.
  uint8_t feed(uint8_t mask, uint32_t now_ms);
};

}  // namespace sys::selftest
