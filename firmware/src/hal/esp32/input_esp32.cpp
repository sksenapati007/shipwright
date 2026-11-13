// Device input HAL: wraps the SDK InputManager. Pins come from the board profile (see board.h for the table).
// InputManager::getState() returns the live pressed mask with bit i = button index i, which is exactly hal::input::Bit
// (Back, Confirm, Left, Right, Up, Down, Power). Debounce lives in input/keys.cpp, not here.
#include <InputManager.h>

#include "hal/input.h"

namespace hal::input {
static_assert(InputManager::BTN_BACK == 0 && InputManager::BTN_CONFIRM == 1 && InputManager::BTN_LEFT == 2 &&
                  InputManager::BTN_RIGHT == 3 && InputManager::BTN_UP == 4 && InputManager::BTN_DOWN == 5 &&
                  InputManager::BTN_POWER == 6,
              "hal::input::Bit mirrors the SDK button indices");

uint8_t raw() {
  static InputManager mgr;
  static bool begun = false;
  if (!begun) {
    begun = true;
    mgr.begin();
  }
  return (uint8_t)(mgr.getState() & 0x7F);
}
}  // namespace hal::input
