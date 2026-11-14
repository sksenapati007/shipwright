// Recovery policy for starting USB Drive (audit F7), free of IDF headers so the host tests can drive it with a fake.
// Once the mass-storage driver has been asked to start, the USB PHY may already be switched to OTG, so a failure there
// must end in handoff + restart: USB-Serial/JTAG (the recovery path, S4) always comes back. Only usb_esp32.cpp calls it.
#pragma once

namespace hal::usb_flow {
// Api needs: bool prepare() (card up and detached; touches no USB pin), bool begin() (the SDK start, may switch the
// PHY), void recover() (handoff to Serial/JTAG then restart; never returns on the device).
// Returns true when started; false only when nothing USB-related was changed (the caller may continue).
template <class Api>
bool start(Api& a) {
  if (!a.prepare()) return false;
  if (a.begin()) return true;
  a.recover();
  return false;  // device: unreachable
}
}  // namespace hal::usb_flow
