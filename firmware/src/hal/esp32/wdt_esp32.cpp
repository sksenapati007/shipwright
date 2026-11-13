// Task watchdog for the app task (plan 2.4: 30 s, a hang becomes a panic and a restart; every restart lands on
// USB-Serial/JTAG because setup() restores the PHY first, S4).
#include <esp_task_wdt.h>

#include "board.h"
#include "hal/esp32/wdt.h"
#include "sys/watchdog.h"

void wdt_start_for_app_task() {
  esp_task_wdt_config_t cfg = {};
  cfg.timeout_ms = board::TASK_WDT_S * 1000u;
  cfg.idle_core_mask = 1u << 0;  // keep watching the CPU0 idle task, as the core's default does
  cfg.trigger_panic = true;
  if (esp_task_wdt_reconfigure(&cfg) != ESP_OK) esp_task_wdt_init(&cfg);
  esp_task_wdt_add(nullptr);  // the calling task
  sys::watchdog::set_feed(wdt_feed);
}

void wdt_feed() { esp_task_wdt_reset(); }
