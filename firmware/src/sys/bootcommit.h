// Boot-time bank safety (plan 2.8 boot flow, S5). NVS keys: sw.boot_try (unconfirmed boot counter),
// sw.last_fail (reason of the last self-test failure).
// Two independent nets: bootloader rollback (installer writes state NEW) and this app-level counter.
#pragma once
#include <stdint.h>

namespace sys::bootcommit {

constexpr int MAX_TRIES = 3;

struct BootInputs {
  bool back_held;
  int boot_try;      // value read from sw.boot_try (0 when absent)
  bool other_valid;  // other bank passes imagecheck (marker not required)
};
struct Decision {
  bool select_other;
  int new_boot_try;  // value to store when continuing
};
// Pure decision table: Back held, or boot_try >= 3, with a valid other bank selects it.
// Otherwise the counter is incremented (saturating at MAX_TRIES) and boot continues.
Decision decide(const BootInputs& in);

enum class Action { Continue, Restart };

// Step 2 of the boot flow. Restart means otadata now selects the other bank; the caller restarts.
Action on_boot();

// Self-test passed: hal::ota::mark_valid() and sw.boot_try cleared.
void confirm();

// Self-test failed: record the reason in sw.last_fail, select the other bank when it validates.
// Restart = caller shows the reason (if the panel works) and restarts; Continue = no valid other bank.
Action on_selftest_fail(const char* reason);

}  // namespace sys::bootcommit
