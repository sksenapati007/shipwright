// UI widgets (plan 2.4). Two groups:
//  1. Direct-drawn pieces used by the display-list renderer (status line, footer, tile grid, card hand), on
//     gfx::Target. These are the ship.* `ui.status/footer/grid/hand` visuals.
//  2. Thin wrappers over the SDK's FreeInkUI list, option dialog and QWERTY keyboard, for C++ screens that need
//     interaction state (selection, typed text) rather than a flow-layout frame.
// Portable: no Arduino or SDK hardware includes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <FreeInkUI.h>
#include <FreeInkUIDisplayTarget.h>

#include "gfx/target.h"
#include "input/keys.h"

namespace ui {

// ---------------- 1. direct-drawn pieces ----------------
namespace widgets {

constexpr int STATUS_H = 34;  // top status band (text + rule)
constexpr int FOOTER_H = 38;  // bottom key-hint band (rule + text)
constexpr int CARD_W = 60, CARD_H = 84, CARD_GAP = 8;

void draw_status(gfx::Target& t, const char* text);  // clears the band, left-aligned small text, rule under it
void draw_footer(gfx::Target& t, const char* text);  // clears the band, rule above it, centred small text

// Largest tile (px, at most 56) such that cols x rows fits max_w x max_h; 0 when even 1 px does not fit.
int grid_tile(int cols, int rows, int max_w, int max_h);
int grid_px_w(int cols, int tile);  // board width including its border
int grid_px_h(int rows, int tile);
// cells: cols*rows chars. ' ' empty, '#' wall, 'o' dot, '@' filled, '*' star, '0'-'9' digit.
void draw_grid(gfx::Target& t, int x, int y, int tile, int cols, int rows, const char* cells);

int hand_per_row(int width);
int hand_height(int ncards, int width);  // cards only, wrapped over rows
// cards: space-joined "AS 10H ??". Cards centre within `width`.
void draw_hand(gfx::Target& t, int x, int y, int width, const char* cards);

}  // namespace widgets

// ---------------- 2. FreeInkUI wrappers ----------------

// A DisplayTarget over a native framebuffer with the Shipwright fonts bound to the SDK slot convention
// (small 16 px, body 20 px Medium, title 20 px Bold, JetBrains Mono), plus the matching DeviceContext.
class Canvas {
 public:
  explicit Canvas(uint8_t* native_fb);
  freeink::ui::DisplayTarget& target() { return t_; }
  const freeink::ui::DeviceContext& device() const { return dev_; }
  uint8_t* fb() const { return fb_; }
  void clear();

 private:
  uint8_t* fb_;
  freeink::ui::DisplayTarget t_;
  freeink::ui::DeviceContext dev_;
};

// Scrolling single-column list. Selection moves with Prev/Left (up) and Next/Right (down), wrapping at the ends.
class ListView {
 public:
  struct Row {
    const char* label = "";
    const char* value = nullptr;
  };
  using RowFn = void (*)(void* ctx, int index, Row* out);
  void set(int count, RowFn fn, void* ctx);
  // True when the selection changed. Ok and Back are the caller's business (selected()).
  bool key(input::Key k);
  void select(int i);
  int selected() const { return sel_; }
  int top() const { return top_; }
  int count() const { return count_; }
  int visible_rows(int h, Canvas& c) const;
  // Draws into the logical rect, scrolling the minimum amount that keeps the selection visible.
  void draw(Canvas& c, int x, int y, int w, int h);

 private:
  int count_ = 0, sel_ = 0, top_ = 0;
  RowFn fn_ = nullptr;
  void* ctx_ = nullptr;
};

// Modal option dialog (title, message, 1..4 options). Borrowed strings.
class Dialog {
 public:
  enum class Kind : uint8_t { None, Chosen, Cancel };
  struct Result {
    Kind kind = Kind::None;
    int index = -1;
  };
  static constexpr int MAX_OPTIONS = 4;
  void open(const char* title, const char* message, const char* const* options, int n, int initial = 0);
  Result key(input::Key k);
  int selected() const { return sel_; }
  void draw(Canvas& c);  // dims what is behind, then draws the panel centred

 private:
  const char* title_ = nullptr;
  const char* message_ = nullptr;
  const char* opts_[MAX_OPTIONS] = {};
  int n_ = 0, sel_ = 0;
};

// On-screen QWERTY keyboard driven by the device keys: Left/Right move within a row (wrapping), Prev/Next move
// between rows, Ok types the focused key (held Ok types its alternate), Back cancels. Shift is one-shot, Mode
// toggles the symbol layer, the Delete key removes the last character (held: clears all), the Ok key submits.
class Keyboard {
 public:
  enum class Result : uint8_t { None, Changed, Submit, Cancel };
  static constexpr size_t TEXT_CAP = 128;
  void open(const char* prompt, const char* initial = "", size_t max_len = TEXT_CAP - 1, bool number_row = true);
  Result key(input::Key k, bool held = false);
  const char* text() const { return text_; }
  // Masked mode (password fields): the text box shows dots; the character just typed stays visible for
  // kRevealMs or until the next typed or deleted character. open() switches the mode off again.
  static constexpr uint32_t kRevealMs = 1000;
  void set_masked(bool on) { masked_ = on; revealing_ = false; }
  bool masked() const { return masked_; }
  struct MaskedView {
    int chars;     // characters in the text (UTF-8 aware): one dot each, the revealed one included
    char last[5];  // the revealed last character (UTF-8, NUL terminated), "" when every character is a dot
  };
  MaskedView masked_view() const;
  // Call from the screen's tick(): Changed once when the reveal has run out (redraw), else None.
  Result tick();
  // UTF-8 text the focused key would type (nullptr for Shift/Mode/Delete/Ok keys).
  const char* focused_output();
  // The focused key (nullptr only for an empty layout).
  const freeink::ui::KeyboardKey* focused_key();
  int focused_row() const { return nav_.row(); }
  // top: pixels reserved above the prompt (a chrome top bar); footer false: the caller draws its own hint bar.
  void draw(Canvas& c, int top = 0, bool footer = true);

 private:
  void rebuild();
  const freeink::ui::KeyboardLayout& layout();
  const char* prompt_ = "";
  char text_[TEXT_CAP] = {};
  size_t len_ = 0, max_len_ = TEXT_CAP - 1;
  bool shifted_ = false, symbols_ = false, number_row_ = true;
  bool masked_ = false, revealing_ = false;
  uint32_t typed_ms_ = 0;
  freeink::ui::KeyboardLayoutBuffer buf_;
  const freeink::ui::KeyboardLayout* layout_ = nullptr;
  freeink::ui::KeyboardNavigator nav_;
};

// A Keyboard (about 1.4 KB) kept on the heap instead of in static DRAM: created on first use and stored in `slot`.
// For screens that type text rarely, so internal DRAM stays under the size_gate ceiling.
Keyboard& lazy_keyboard(Keyboard*& slot);
// One heap Keyboard shared by the Wi-Fi, Browser, Reminders, Focus and Settings screens (only one is ever open).
// Callers reset it with `shared_keyboard() = Keyboard()` when they enter, as they did with their own copy.
Keyboard& shared_keyboard();

}  // namespace ui
