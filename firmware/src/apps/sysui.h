// Shared pieces for the launcher and system screens (Home, Settings, Transfer, USB Drive, Diagnostics) on the
// Shipwright chrome (ui/chrome.h): the live top bar, the key-hint bar, icon rows (one or two lines), section
// headers and word-wrapped paragraphs. Drawn straight on the native framebuffer through ui::chrome::Painter.
// Portable: hal/* and portable modules only.
#pragma once
#include "gfx/icons.h"
#include "sys/cardcheck.h"
#include "ui/chrome.h"

namespace apps {
namespace sysui {

// Geometry comes from ui/layout.h (the grid); these are sysui's names for it.
constexpr int ROW1_H = ui::layout::ROW1_H;     // one-line row (icon, label, optional trailing text, chevron)
constexpr int ROW2_H = ui::layout::ROW2_H;     // two-line row (bold label, small second line)
constexpr int SECTION_H = ui::layout::SECTION_H;
constexpr int DIVIDER_H = ui::layout::DIVIDER_H;  // hairline gap between groups of rows
constexpr int ICON_X = ui::layout::ICON_X;
constexpr int TEXT_X = ui::layout::TEXT_X;

// Top bar with the live Wi-Fi / battery (percent, "?%" when the gauge is unknown) / clock state (clock hidden when the
// RTC is not set).
void top_bar(ui::chrome::Painter& p, const char* title);
// True when the battery percent (integer, or unknown) differs from what the last top_bar() drew: the shell redraws a
// system screen only then, so the status bar costs no refresh while the percent stays put. False before any top_bar().
bool battery_changed();
// Four labels left to right: Back, Ok, Left, Right (ui::chrome slot order). Null or "" = blank.
void hint_bar(ui::chrome::Painter& p, const char* back, const char* ok, const char* left, const char* right);

struct Row {
  const char* icon = nullptr;   // gfx icon name (nullptr: no icon)
  const char* label = "";
  const char* sub = nullptr;    // second line (two-line rows only)
  const char* trail = nullptr;  // small text in the right column, left of the chevron slot
  int signal = -1;              // Wi-Fi bars 0..4 in the right column (like a trail); -1 = none
  bool two_line = false;
  bool selected = false;        // inverted
  bool chevron = true;
  bool pinned = false;          // pin mark, left of the trail
  bool rule = false;            // hairline under the row (when not selected)
};
inline int row_h(const Row& r) { return r.two_line ? ROW2_H : ROW1_H; }
// Draws one row with its top at y over the full width; returns its height.
int draw_row(ui::chrome::Painter& p, int y, const Row& r);
// Small bold caps-less header with a hairline; returns SECTION_H.
int draw_section(ui::chrome::Painter& p, int y, const char* text);
// Hairline gap; returns DIVIDER_H.
int draw_divider(ui::chrome::Painter& p, int y);
// Icon in ink (white = on an inverted background).
void draw_icon_ink(gfx::Target& t, int x, int y, const char* name, bool white, int scale = 1);
// Dialog note: big icon (nullptr: none), heading and up to three paragraphs on the left margin, starting NOTE_TOP below
// the top of `c`; the same geometry for every dialog screen.
void draw_note(ui::chrome::Painter& p, const ui::chrome::Rect& c, const char* icon, const char* heading,
               const char* l1, const char* l2 = nullptr, const char* l3 = nullptr);
// The unified SD card state screen body (No SD card / SD card unreadable / SD card full): icon, the state as heading
// and what to do. Home, Library, Dock and Transfer use it when they need the card; the Check card page uses it too.
void draw_card_state(ui::chrome::Painter& p, const ui::chrome::Rect& c, sys::cardcheck::State s);
// Word-wrapped paragraph in [x, x + w); returns the y below the last line.
// centred: each line is centred on the middle of [x, x + w) instead of starting at x.
int draw_para(ui::chrome::Painter& p, int x, int y, int w, const char* text, ui::chrome::Font f = ui::chrome::Font::Body,
              bool centred = false);

}  // namespace sysui

class Transfer;
class UsbDrive;
class WifiTransfer;
// Chrome frames for the Transfer menu and USB Drive (transfer.cpp, usbdrive.cpp); the shell screens call these.
void draw_transfer(const Transfer& t);
void draw_usbdrive(const UsbDrive& u);
void draw_wifitransfer(const WifiTransfer& w);  // transfer.cpp
}  // namespace apps
