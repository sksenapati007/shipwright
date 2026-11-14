// Optional display HAL addition (Phase 9.5 C1; the frozen hal/display.h is unchanged).
// A quiet clock wake boots from deep sleep: the panel glass still shows the page drawn before sleep, but the host-held
// previous frame and the SDK buffers are white (RAM was lost) and begin(false) marks the controller "needs a full clear".
// seed_baseline() tells the HAL what is on the glass, so the next Fast refresh is a normal partial diff, not a flash.
// Same path as the device wake() after a controller sleep: prev buffer, SDK buffers, UC8279 OLD plane. No LUT, no voltage.
#pragma once

namespace hal::display {
// Call after begin(): the frame that is physically on the glass must be in fb(). It becomes prev(), the SDK pair is
// re-seeded, the first-refresh full clear is cancelled. False when begin() did not succeed. fb() is unchanged.
bool seed_baseline();
}  // namespace hal::display
