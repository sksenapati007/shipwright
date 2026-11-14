// Shared pieces for the launcher and system screens (Home, Settings, Transfer, USB Drive, Diagnostics) on the
// Shipwright chrome (ui/chrome.h): the live top bar, the key-hint bar, icon rows (one or two lines), section
// headers and word-wrapped paragraphs. Drawn straight on the native framebuffer through ui::chrome::Painter.
// Portable: hal/* and portable modules only.
#pragma once
#include "gfx/icons.h"
#include "ui/chrome.h"

namespace apps {
namespace sysui {

constexpr int ROW1_H = 56;     // one-line row (icon, label, optional trailing text, chevron)
constexpr int ROW2_H = 66;     // two-line row (bold label, small second line)
constexpr int SECTION_H = 34;  // section header
constexpr int DIVIDER_H = 16;  // hairline gap between built-ins and ships
constexpr int ICON_X = ui::chrome::MARGIN;
constexpr int TEXT_X = ui::chrome::MARGIN + gfx::ICON_PX + 14;

// Top bar with the live Wi-Fi / battery / clock state (clock hidden when the RTC is not set).
void top_bar(ui::chrome::Painter& p, const char* title);
// Four labels left to right: Back, Ok, Left, Right (ui::chrome slot order). Null or "" = blank.
void hint_bar(ui::chrome::Painter& p, const char* back, const char* ok, const char* left, const char* right);

struct Row {
  const char* icon = nullptr;   // gfx icon name (nullptr: no icon)
  const char* label = "";
  const char* sub = nullptr;    // second line (two-line rows only)
  const char* trail = nullptr;  // small text at the right, before the chevron (one-line rows)
  bool two_line = false;
  bool selected = false;        // inverted
  bool chevron = true;
  bool pinned = false;          // pin mark before the chevron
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
// Word-wrapped paragraph in [x, x + w); returns the y below the last line.
int draw_para(ui::chrome::Painter& p, int x, int y, int w, const char* text, ui::chrome::Font f = ui::chrome::Font::Body);

}  // namespace sysui

class Transfer;
class UsbDrive;
class WifiTransfer;
// Chrome frames for the Transfer menu and USB Drive (transfer.cpp, usbdrive.cpp); the shell screens call these.
void draw_transfer(const Transfer& t);
void draw_usbdrive(const UsbDrive& u);
void draw_wifitransfer(const WifiTransfer& w);  // transfer.cpp
}  // namespace apps
