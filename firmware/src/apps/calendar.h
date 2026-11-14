// Calendar app (plan 2.4, 3.2, Phase 7B): month grid with event dots, day list, event detail, over sys::calstore
// (/data/calendar.jsonl only). Keys: month view Left/Right move a day (held: a month), Prev/Next a week, Ok opens the
// day (held: back to today), Back leaves; day view Left/Right/Prev/Next move the selection, Ok opens the event, held
// Left/Right changes day; event view Left/Right show the neighbouring event of the day. Back goes up one level.
// The week start is settings key cal.week_start (0 = Sunday .. 6 = Saturday). Portable.
#pragma once
#include <stdint.h>

#include "ui/screen.h"

namespace apps {
namespace calendar {

enum class View : uint8_t { Month, Day, Event };

extern const ui::Screen calendar_screen;

// Test and shell hooks.
View view();
int32_t selected_day();      // local day number (days since 1970-01-01)
int day_event_count();       // events listed for the selected day
int selected_row();          // selection inside the day list
void select_day(int32_t day);
void reset();                // forget everything (frees the store)

}  // namespace calendar
}  // namespace apps
