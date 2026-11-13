// FROZEN in Phase 0 (plan 2.4).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace hal::input {
enum Bit : uint8_t { Back = 1, Ok = 2, Left = 4, Right = 8, Prev = 16, Next = 32, Power = 64 };
uint8_t raw();  // current pressed mask (active-low handled inside)
}  // namespace hal::input
