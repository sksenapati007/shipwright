// Shipwright OS device entry point: the Phase 1 bring-up shell. Boots straight into Diagnostics (apps/diagnostics),
// which runs the boot flow of plan 2.8. Allowed to include Arduino.h and SDK hardware headers (portability rule, 2.4).
#include <Arduino.h>
#include <BoardConfig.h>

#include "apps/diagnostics.h"
#include "board.h"
#include "budget.h"
#include "hal/esp32/usb_boot.h"
#include "hal/power.h"
#include "vendor_link.h"
#include "version.h"

// The app runs in the Arduino loop task: 32 KB stack (plan 1.6).
SET_LOOP_TASK_STACK_SIZE(budget::APP_TASK_STACK);

// 2.8 step 5: the core must not confirm the image by itself before the boot self-test has passed.
// Overrides the core's weak symbol (BUILD-FACTS.md).
extern "C" bool verifyRollbackLater() { return true; }

static apps::Diagnostics g_diag;

static void log_line(const char* line) { Serial.println(line); }

void setup() {
  usb_boot_restore_serial_jtag();  // S4: first statement, so every reset lands on USB-Serial/JTAG
  BoardConfig::holdPowerRails();   // latch the peripheral rail (as CrossPoint does)
  Serial.begin(115200);
  // Referencing the marker keeps it in the image: the installer's board check (S3) looks for it.
  Serial.printf("Shipwright %s %s\n", version::VERSION, version::BOARD_TAG);
  const VendorLinkInfo vl = vendor_link_probe();
  Serial.printf("vendor: %s sha=%02x qr=%d font=%d refs=%d\n", vl.lua_version, vl.sha256_abc_0, vl.qr_hi_size,
                vl.font_ui_lineh, vl.sdk_refs);
  g_diag.set_log(log_line);
  if (g_diag.boot() == apps::Flow::Restart) hal::power::restart();
}

void loop() {
  if (g_diag.loop_once() == apps::Flow::Restart) hal::power::restart();
  hal::power::idle(board::KEY_SAMPLE_MS);
}
