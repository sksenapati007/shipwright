// Built-in icon set (Phase 4.5 L2): 48 glyphs from pixelarticons v2.4.2 (MIT, Gerrit Halfmann), rasterised exactly to
// 1-bit 24x24 by scripts/gen_icons.py plus a 2x (48x48) nearest-neighbour scale. icons.cpp is generated and committed;
// the firmware build needs no Python. Bits are stored 1 = white, MSB first (the frame / .sbm convention), so
// Target::blit(..., transparent=true) draws only the ink. Portable.
//
// Name -> pixelarticons SVG (firmware/assets/icons/<svg>.svg). Used by:
//   book        book-open          Read
//   library     library            Library
//   gamepad     gamepad            Games
//   globe       globe              Browser
//   calendar    calendar           Calendar
//   chat        message-text       Messages
//   message     message            Pages
//   inbox       inbox              Companion
//   bell        bell               Alarms, notices
//   github      github             GitHub connection
//   code        code               generic "code" / ships
//   chart       chart              Stocks, Analytics
//   clock       clock              Clock
//   cloud       cloud              weather: overcast
//   sun         sun                weather: clear
//   moon        moon               weather: clear night
//   cloud-sun   cloud-sun          weather: partly cloudy
//   rain        waves-arrow-down   weather: rain (no rain glyph in the set)
//   snow        snowflake          weather: snow
//   fog         waves              weather: fog (no fog glyph in the set)
//   thunder     zap                weather: thunderstorm
//   mail        mail               mail
//   gmail       gmail              Gmail
//   folder      folder             files
//   drive       server             Drive
//   wifi        wifi               Wi-Fi
//   usb         usb                USB Drive
//   settings    sliders            Settings
//   gear        gear               system
//   download    download           Dock
//   upload      upload             Transfer (send)
//   transfer    arrows-horizontal  Transfer
//   anchor      anchor             Shipwright
//   ship        ship               Ships
//   flag        flag               fallback "ship-ish"
//   pin         map-pin            location
//   chevron-right chevron-right    list affordance
//   heart       heart              favourites
//   info        circle-info        Diagnostics
//   battery     battery            battery
//   invert      invert             Settings: Invert colours
//   timer       hourglass          Timer
//   focus       target             Focus
//   add         plus-box           Focus: Add task
//   files       files              Files
//   stats       chart-line         Reading stats
//   news        article            News (Pages keeps `message`)
//   connect     link               Home: the Connect folder
#pragma once
#include <stdint.h>

#include "gfx/target.h"

namespace gfx {

constexpr int ICON_PX = 24;
constexpr int ICON_PX_2X = 48;

struct Icon {
  const char* name;
  const uint8_t* x1;  // 24x24, 3 bytes per row, 72 bytes
  const uint8_t* x2;  // 48x48, 6 bytes per row, 288 bytes
};

// Case-sensitive lookup; nullptr for an unknown (or null) name.
const Icon* icon(const char* name);
int icon_count();
const Icon* icon_at(int i);

// Draws an icon with its top-left at (x, y): scale 1 = 24 px, 2 = 48 px; ink only (background untouched).
// Returns false for a null icon or any other scale.
inline bool draw_icon(Target& t, int x, int y, const Icon* ic, int scale = 1) {
  if (!ic || (scale != 1 && scale != 2)) return false;
  const int n = ICON_PX * scale;
  t.blit(x, y, n, n, scale == 1 ? ic->x1 : ic->x2, n / 8, true);
  return true;
}
inline bool draw_icon(Target& t, int x, int y, const char* name, int scale = 1) {
  return draw_icon(t, x, y, icon(name), scale);
}

}  // namespace gfx
