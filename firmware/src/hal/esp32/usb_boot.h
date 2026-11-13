// Device-private boot hook for the USB peripheral (plan S4). Implemented in usb_esp32.cpp, the only file allowed to
// touch the USB PHY registers. main.cpp calls this as the first statement of setup().
#pragma once

// Clears the software PHY-select bits so every reset lands on USB-Serial/JTAG, which keeps the device flashable.
// Register-only: it never drives a pin and never enables the USB-OTG peripheral.
void usb_boot_restore_serial_jtag();
