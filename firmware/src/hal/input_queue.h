// Key samples taken while the main loop is blocked (an e-paper refresh holds it for 0.5-1.3 s). Added in on-device
// session 1 (14 Nov 2026): before it, a key press during a refresh was lost. hal/input.h stays frozen; this is a
// separate, optional API.
//
// The shell calls sample_start() just before its own redraw refresh and sample_stop() after it (only there: frames
// that other code shows while it blocks, such as "Working..." or search progress, do not sample, so their key
// handling and the shell's never see the same press twice). In between, the device
// samples the key mask every 10 ms from a timer and keeps the samples in a small ring. The main loop feeds them, in
// order and with their own timestamps, to input::Keys before it reads the live mask. No timer runs outside a
// refresh, so light sleep between key presses is not affected.
#pragma once
#include <stdint.h>

namespace hal::input {
constexpr int kSampleRing = 256;  // 2.5 s of 10 ms samples: longer than the slowest refresh (Deep)
void sample_start();
void sample_stop();
// Oldest sample first. False when the ring is empty.
bool take_sample(uint8_t* raw, uint32_t* ms);
}  // namespace hal::input
