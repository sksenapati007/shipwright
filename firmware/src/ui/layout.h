// Shipwright layout grid: the one set of geometry constants for the status bar, key-hint bar, list rows, section
// headings, dialog notes and centred screens. Chrome (ui/chrome.cpp), the shared row painter (apps/sysui.cpp) and every
// system screen use ONLY these names: a screen that needs a number the grid does not have adds it here.
//
// The grid (480 x 800 logical portrait):
//   x:  MARGIN | icon column ICON_X (24 px) | ICON_GAP | text column TEXT_X ....... | trail | chevron column | MARGIN
//   y:  TOP_H bar, then content, STATUS_LINE_H (optional), HINT_H bar. Rows are stacked with no gaps.
// Single-line text is centred vertically in its row with center(row_h, line_h); icons likewise.
// Portable: no hardware includes.
#pragma once
#include "gfx/icons.h"
#include "gfx/target.h"

namespace ui {
namespace layout {

// ---- screen and bars ----
constexpr int SCREEN_W = gfx::W;
constexpr int SCREEN_H = gfx::H;
constexpr int MARGIN = 14;         // side gutter, left and right
constexpr int CONTENT_W = SCREEN_W - 2 * MARGIN;
constexpr int TOP_H = 44;          // title band including its hairline (the hairline is the last pixel row)
constexpr int TOP_INNER_H = TOP_H - 1;  // band above the hairline: bar text and icons centre in this
constexpr int HINT_H = 40;         // key-hint band including its hairline (the hairline is the first pixel row)
constexpr int HINT_SLOTS = 4;
constexpr int HINT_SLOT_W = SCREEN_W / HINT_SLOTS;
constexpr int HINT_PAD = 8;        // a hint label may use its slot minus this
constexpr int STATUS_LINE_H = 34;  // optional line above the hint bar

// ---- QR sign-in screen (Connections) ----
constexpr int QR_BOX = 296;    // square the QR code is drawn in
constexpr int QR_TOP = 16;     // content top to the box
constexpr int BLOCK_GAP = 18;  // between stacked blocks of text

// ---- columns ----
constexpr int ICON_PX = gfx::ICON_PX;
constexpr int ICON_PX_2X = gfx::ICON_PX_2X;
constexpr int ICON_X = MARGIN;                       // icon column, left edge
constexpr int ICON_GAP = 14;                         // icon column to text column
constexpr int TEXT_X = ICON_X + ICON_PX + ICON_GAP;  // text column, left edge (label, second line)
constexpr int RIGHT_X = SCREEN_W - MARGIN;           // right edge of the right column
constexpr int CHEVRON_X = RIGHT_X - ICON_PX;         // chevron column, left edge (its right edge is RIGHT_X)
constexpr int RIGHT_GAP = 8;                         // between a right-column mark and what lies left of it
constexpr int TRAIL_GAP = 12;                        // between a trailing value and the label

// ---- rows ----
constexpr int ROW1_H = 56;     // one-line row
constexpr int ROW2_H = 66;     // two-line row (bold label, small second line)
constexpr int LINE_GAP = 2;    // between the label and the second line of a two-line row
constexpr int RULE_H = 1;      // hairline thickness
constexpr int SECTION_H = 34;  // section heading including its rule
constexpr int SECTION_PAD = 4; // text sits this much below the centre of the band above the rule
constexpr int DIVIDER_H = 16;  // hairline gap between groups of rows
constexpr int INTRO_GAP = 8;   // above and below an intro paragraph that precedes a list

// ---- status bar pieces ----
constexpr int BAR_GAP = 12;        // between two indicators in the top bar
constexpr int WIFI_W = 22, WIFI_H = 14;
constexpr int BATT_W = 26, BATT_H = 14, BATT_NUB_W = 3, BATT_BOLT_W = 10;
constexpr int BATT_TEXT_GAP = 6;   // between the percent text and the battery icon

// ---- dialog notes (icon, heading, paragraphs), left aligned on the margin ----
constexpr int NOTE_TOP = 28;       // from the top of the content rect
constexpr int NOTE_ICON_GAP = 20;  // under the big icon
constexpr int NOTE_HEAD_GAP = 10;  // under the heading
constexpr int NOTE_LINE_GAP = 6;   // under a paragraph
constexpr int PARA_LEAD = 4;       // extra leading inside a wrapped paragraph

// ---- detail pages (Dock): big icon beside a title, a rule, a summary and a full-width button ----
constexpr int DETAIL_TOP = 18;
constexpr int DETAIL_ICON_GAP = 16;   // big icon to its title column
constexpr int DETAIL_TITLE_GAP = 4;   // title to byline
constexpr int DETAIL_BELOW_ICON = 22;
constexpr int DETAIL_RULE_GAP = 8;    // text to the rule below it
constexpr int DETAIL_AFTER_RULE = 14;
constexpr int BUTTON_H = 52;
constexpr int BUTTON_BOTTOM = 16;     // from the bottom of the content rect
constexpr int BUTTON_FRAME = 2;

// ---- passcode / URL screen (Wi-Fi transfer), centred on the screen axis ----
constexpr int PIN_TOP = 22;
constexpr int PIN_LABEL_GAP = 10;
constexpr int PIN_DIGIT_SCALE = 14;
constexpr int PIN_BELOW = 34;
constexpr int PIN_INFO_GAP = 12;
constexpr int PIN_URL_GAP = 14;

// ---- keyboard screen prompt (Wi-Fi password) ----
constexpr int PROMPT_TOP = 18;     // from the top bar
constexpr int PROMPT_MSG_TOP = 118;

// ---- sleep / lock screen (centred on the screen axis) ----
constexpr int SLEEP_ART_TOP = 40;
constexpr int SLEEP_TEXT_MARGIN = 32;
constexpr int SLEEP_QUOTE_GAP = 34;   // art to the quote
constexpr int SLEEP_QUOTE_STEP = 28;  // quote line pitch
constexpr int SLEEP_WHO_PAD = 6;
constexpr int SLEEP_WHO_DASH = 16, SLEEP_WHO_GAP = 8;
constexpr int SLEEP_TAG_GAP = 26;     // attribution to the tagline
constexpr int SLEEP_BOTTOM = 20;      // status line to the bottom edge
constexpr int SLEEP_FLAT_HEAD = 60, SLEEP_FLAT_RULE = 112, SLEEP_FLAT_RULE_W = 120, SLEEP_FLAT_L1 = 140,
              SLEEP_FLAT_L2 = 172;

// ---- diagnostics (left column of label / value pairs, then boxes) ----
constexpr int DIAG_TOP = 8;           // under the top bar
constexpr int DIAG_VALUE_X = 128;
constexpr int DIAG_STEP = 24;
constexpr int DIAG_HEAD_STEP = 34;
constexpr int DIAG_FAIL_TOP = 24;
constexpr int DIAG_RULE_GAP = 12;     // under a section rule
constexpr int DIAG_KEY_W = 100, DIAG_KEY_H = 52, DIAG_KEY_GAP = 12;  // key tester boxes
constexpr int DIAG_KEY_AFTER = 4;     // under the boxes
constexpr int DIAG_LAST_STEP = 36;
constexpr int DIAG_BAND_Y = 712, DIAG_BAND_H = 36;  // tier test band above the hint bar

// Offset that centres a span of `inner` inside `outer` (integer, rounds down).
constexpr int center(int outer, int inner) { return (outer - inner) / 2; }
// Left edge of a span of width w centred on the screen axis.
constexpr int center_x(int w) { return center(SCREEN_W, w); }
// Centre x of hint slot i.
constexpr int slot_center_x(int i) { return HINT_SLOT_W * i + HINT_SLOT_W / 2; }

}  // namespace layout
}  // namespace ui
