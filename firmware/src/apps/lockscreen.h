// Lock screen (Phase 8 task 8L): what the sleep screen shows when Settings > Lock screen is not "Ship art".
// draw() paints the chosen page (todo list, reminders, GitHub issues, weather, news, current book) into the framebuffer
// with a footer "updated <age> . NN%" (or "updated <age> . offline" when the last refresh was skipped or failed). Live
// pages read their caches (see sys/quietwake.h); nothing here touches the network. The ship-art sleep screen stays in
// apps/shell.cpp and is not changed. Portable: hal/*, sys/*, net/* data readers, gfx, ui.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace apps {
namespace lockscreen {

struct View {
  bool offline = false;  // footer says "offline" instead of the battery percent
};

// The configured mode is not Ship art.
bool custom();
// Work that needs the card and the CPU before the frame is drawn: for "Current book" it makes sure the cover thumbnail
// is cached (/cache/lock_cover_<id8>.sbm). Cheap when nothing is needed; never fails the caller.
void prepare_for_sleep();
// Clears the framebuffer and draws the configured page and footer. `now` is UTC unix seconds (0 = clock not set).
void draw(const View& v, int64_t now);
// Footer text. updated <= 0: "not updated yet". Local pages pass updated = now ("updated just now").
void footer_text(int64_t now, int64_t updated, bool offline, char* out, size_t cap);


// ---- Clock page without a flash (Phase 9.5 C1) ----
// The Clock frame is a pure function of a few inputs (minute shown in local time, battery percent, 12/24 h, paused reason,
// footer flags). draw() remembers them; save_baseline() (just before deep sleep, after the frame was shown) stores them in
// NVS sw.lk_base with a checksum; render_baseline() redraws that frame into the framebuffer byte for byte, so a quiet wake can
// seed the display with what is on the glass and draw the new minute as a partial refresh. No big data is kept in RAM or NVS.
void save_baseline();    // stores the last drawn Clock frame; deletes the record when the last draw was not a Clock frame
void clear_baseline();   // deletes the record (normal boot, any other sleep screen)
bool render_baseline();  // draws the saved frame into hal::display::fb(); false when the record is missing or invalid
// Clock mode only: if the last drawn frame was a live one but no timed wake will follow any more (the battery fell under
// the limit during the wake), redraw it as the paused page and return true (the caller shows it).
bool redraw_if_paused(int64_t now);

// ---- Smart page (Phase 9.5 S1) ----
// Mode Smart draws clock + weather/AQI + two headlines + a notification badge (see sys/quietwake.h). It shares the Clock page's
// baseline functions above (record version 2 also holds the notification count and the weather / news cache stamps; the
// baseline is refused when a cache changed since). The headline text of one list entry: at most two lines of `width_px` in the
// Smart headline font, the last one cut with "..."; returns the line count (0 for an empty title). Exposed for tests.
int smart_headline_lines(const char* title, int width_px, char (*lines)[200]);
// The notification count the Smart badge shows at `now`: unread pages (shared by Pages, Messages and the Companion's chat rows)
// plus reminders due and not dismissed.
int notification_count(int64_t now);

// ---- Thought of the day page (Phase 9.8 Q1) ----
// Mode Thought draws a pixel-art scene, the day's quote in large serif type, its author and the date (see sys/quietwake.h and sys/quotes.h).
// Exposed for tests: how `text` is laid out on that page (serif size 30, 24 or 20 px; line count; the height the lines need against the
// height the page has for them; `cut` is true only when even 20 px does not fit and the last line ends in "...").
struct ThoughtFit {
  int size_px = 0, lines = 0, height = 0, area = 0;
  bool cut = false;
};
ThoughtFit thought_fit(const char* text);

// ---- Shloka of the day page (Phase 9.9 S1) ----
// Mode Shloka draws a sacred-symbol scene, the day's Devanagari verse in large type, its source, the English meaning and the date (see
// sys/shloka.h, text/deva_line.h, gfx/shloka_art.h). Exposed for tests: how `verse` ("line\nline") and `meaning` are laid out on that page
// (Devanagari size in px, the verse lines after any balanced wrapping, the height they need against the height the page has for them,
// the widest line against the width available, whether a line had to be wrapped, whether it all fits, the meaning's lines and whether it
// had to be cut). `fits` false or `meaning_cut` true is a content bug the data test rejects.
struct ShlokaFit {
  int size_px = 0, lines = 0, height = 0, area = 0, width = 0, max_width = 0, meaning_lines = 0;
  bool wrapped = false, fits = false, meaning_cut = false;
};
ShlokaFit shloka_fit(const char* verse, const char* meaning);
// What drawing the most recent Shloka page cost (host measurement for the device estimate): shaping calls, the glyph arena's high water
// and its size, the most PSRAM held at once (arena plus HarfBuzz), and the size and line count chosen.
struct ShlokaStats {
  size_t arena_used = 0, arena_size = 0;
  uint32_t shapes = 0, psram_peak = 0;
  int size_px = 0, lines = 0;
};
ShlokaStats shloka_stats();

}  // namespace lockscreen
}  // namespace apps
