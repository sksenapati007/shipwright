// Device-private task watchdog helper (plan 2.4, S4). Implemented in wdt_esp32.cpp. main.cpp calls it.
#pragma once

// Reconfigures the TWDT to board::TASK_WDT_S with panic on timeout and subscribes the calling (Arduino loop) task.
// Call first thing in setup(), after usb_boot_restore_serial_jtag().
void wdt_start_for_app_task();
// Feeds the watchdog for the calling task. Also installed as the portable sys::watchdog feed hook.
void wdt_feed();
