// Shipwright OS device entry point. Phase 0: boots, logs the board marker, idles.
// Allowed to include Arduino.h and SDK hardware headers (portability rule, plan 2.4).
#include <Arduino.h>

#include "board.h"
#include "budget.h"
#include "hal/power.h"
#include "vendor_link.h"
#include "version.h"

// The app runs in the Arduino loop task: 32 KB stack (plan 1.6).
SET_LOOP_TASK_STACK_SIZE(budget::APP_TASK_STACK);

void setup() {
  // ponytail: bare bring-up, Phase 1 adds the S4 USB PHY reset first and the boot self-test (2.8)
  Serial.begin(115200);
  // Referencing the marker keeps it in the image: the installer's board check (S3) looks for it.
  Serial.printf("Shipwright %s %s\n", version::VERSION, version::BOARD_TAG);
  const VendorLinkInfo vl = vendor_link_probe();
  Serial.printf("vendor: %s sha=%02x qr=%d font=%d refs=%d\n", vl.lua_version, vl.sha256_abc_0, vl.qr_hi_size,
                vl.font_ui_lineh, vl.sdk_refs);
}

void loop() { hal::power::idle(1000); }
