// Shipwright OS device entry point: the Phase 2 shell (apps/shell). Boots through the plan 2.8 flow (apps/diagnostics
// holds the self-test) into Home, then runs the loop of plan 2.4. Allowed to include Arduino.h and SDK hardware headers (portability rule, 2.4).
#include <Arduino.h>
#include <BoardConfig.h>

#include "apps/shell.h"
#include "board.h"
#include "budget.h"
#include "hal/esp32/usb_boot.h"
#include "hal/esp32/wdt.h"
#include "hal/power.h"
#include "vendor_link.h"
#include "version.h"

// The app runs in the Arduino loop task: 32 KB stack (plan 1.6).
SET_LOOP_TASK_STACK_SIZE(budget::APP_TASK_STACK);

// 2.8 step 5: the core must not confirm the image by itself before the boot self-test has passed.
// Overrides the core's weak symbol (BUILD-FACTS.md).
extern "C" bool verifyRollbackLater() { return true; }

static void log_line(const char* line) { Serial.println(line); }

void setup() {
  usb_boot_restore_serial_jtag();  // S4: first statement, so every reset lands on USB-Serial/JTAG
  wdt_start_for_app_task();        // 2.4: the app task is on the 30 s task watchdog
  BoardConfig::holdPowerRails();   // latch the peripheral rail (as CrossPoint does)
  Serial.begin(115200);
  // Never block on the USB-CDC log. With a USB host attached that does not read the port (cable in, no terminal
  // open), each write waited up to 20 x 100 ms. The self-test log then held the loop task past the task watchdog,
  // the chip reset before the self-test confirmed the image, and the bootloader rolled back (session 1, 14 Nov 2026,
  // core dump: loopTask in HWCDC::write from Diagnostics::logf). With 0 ms a full buffer drops the log line instead.
  Serial.setTxTimeoutMs(0);
  // Referencing the marker keeps it in the image: the installer's board check (S3) looks for it.
  Serial.printf("Shipwright %s %s\n", version::VERSION, version::BOARD_TAG);
  const VendorLinkInfo vl = vendor_link_probe();
  Serial.printf("vendor: %s sha=%02x qr=%d font=%d refs=%d\n", vl.lua_version, vl.sha256_abc_0, vl.qr_hi_size,
                vl.font_ui_lineh, vl.sdk_refs);
  apps::shell::set_log(log_line);
  if (apps::shell::boot() == apps::Flow::Restart) hal::power::restart();
}

bool usb_host_present();
bool usb_debug_sample(uint32_t* frame, bool* plugged);
void loop() {
  wdt_feed();
  {  // USB host detection log for the first 90 s after boot (on-device session 1: the port drops ~20 s after boot)
    static uint32_t s_next = 0;
    const uint32_t now = millis();
    if (now < 90000 && now >= s_next) {
      s_next = now + 2000;
      uint32_t fr = 0;
      bool pl = false;
      usb_debug_sample(&fr, &pl);
      Serial.printf("usb: frame=%lu plugged=%d host=%d\n", (unsigned long)fr, pl ? 1 : 0, usb_host_present() ? 1 : 0);
    }
  }
  if (apps::shell::loop_once() == apps::Flow::Restart) hal::power::restart();
  hal::power::idle(board::KEY_SAMPLE_MS);
}
