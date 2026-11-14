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

// True when the most recent sw.boot_try write failed (NVS full). The app-level counter may then not advance; the
// bootloader rollback (state NEW) and Back held at boot still recover. Cleared by the next successful write.
bool boot_try_write_failed();

// Step 2 of the boot flow. Restart means otadata now selects the other bank; the caller restarts.
Action on_boot();

// Self-test passed: hal::ota::mark_valid() and sw.boot_try cleared.
void confirm();

// Self-test failed: record the reason in sw.last_fail, select the other bank when it validates.
// Restart = caller shows the reason (if the panel works) and restarts; Continue = no valid other bank.
Action on_selftest_fail(const char* reason);

// ---- on-device update and "Boot other firmware" (Phase 9, apps/update) ----
enum class Switch { Ok, NoOtherBank, Refused, WriteFailed };
const char* switch_name(Switch r);

// "Boot other firmware": selects the bank that is not running with state VALID. Refuses (Refused, zero writes)
// unless that bank passes imagecheck (marker not required: it may hold CrossPoint).
Switch boot_other();

// Last step of an on-device update. `bank_index` is the index in hal::ota::banks() of the freshly written bank. It must
// not be the running bank and must pass imagecheck WITH the Shipwright board marker (re-checked here, so no caller can
// switch to an unchecked image). Selects it with state NEW (the next boot self-tests and confirms) and clears
// sw.boot_try. Refused / NoOtherBank = zero otadata writes.
Switch commit_update(int bank_index);

}  // namespace sys::bootcommit
