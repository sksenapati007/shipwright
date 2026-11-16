#include <climits>
#include "ui/punct_fallback.h"
#include "ui/widgets.h"

#include <string.h>

#include "hal/clock.h"

#include "gfx/fonts/JetBrains16Font.h"
#include "gfx/fonts/JetBrains20BoldFont.h"
#include "gfx/fonts/JetBrains20Font.h"
#include "input/keys.h"

namespace ui {
namespace fu = freeink::ui;

// ---------------- 1. direct-drawn pieces ----------------
namespace widgets {

using gfx::Font;
using gfx::Ink;

void draw_status(gfx::Target& t, const char* text) {
  t.fill(0, 0, gfx::W, STATUS_H, Ink::White);
  if (text) t.text(16, 6, text, Font::Small);
  t.hline(16, STATUS_H - 2, gfx::W - 32, 1);
}

void draw_footer(gfx::Target& t, const char* text) {
  const int y = gfx::H - FOOTER_H;
  t.fill(0, y, gfx::W, FOOTER_H, Ink::White);
  t.hline(16, y, gfx::W - 32, 1);
  if (text) {
    const int tw = t.text_width(text, Font::Small);
    t.text((gfx::W - tw) / 2, y + 9, text, Font::Small);
  }
}

constexpr int TILE_MAX = 56;
constexpr int BORDER = 2;

int grid_tile(int cols, int rows, int max_w, int max_h) {
  if (cols < 1 || rows < 1) return 0;
  int tw = (max_w - 2 * BORDER) / cols, th = (max_h - 2 * BORDER) / rows;
  int t = tw < th ? tw : th;
  if (t > TILE_MAX) t = TILE_MAX;
  return t < 1 ? 0 : t;
}
int grid_px_w(int cols, int tile) { return cols * tile + 2 * BORDER; }
int grid_px_h(int rows, int tile) { return rows * tile + 2 * BORDER; }

void draw_grid(gfx::Target& t, int x, int y, int tile, int cols, int rows, const char* cells) {
  if (tile < 1 || !cells) return;
  t.frame(x, y, grid_px_w(cols, tile), grid_px_h(rows, tile), BORDER);
  const int ox = x + BORDER, oy = y + BORDER;
  for (int r = 0; r < rows; r++)
    for (int c = 0; c < cols; c++) {
      const char ch = cells[r * cols + c];
      const int px = ox + c * tile, py = oy + r * tile;
      switch (ch) {
        case '#': t.fill(px, py, tile, tile, Ink::Black); break;
        case '@': {
          const int in = tile >= 6 ? 1 : 0;
          t.fill(px + in, py + in, tile - 2 * in, tile - 2 * in, Ink::Black);
          break;
        }
        case 'o': {
          int d = tile / 3;
          if (d < 2) d = 2;
          if (d > tile) d = tile;
          t.fill(px + (tile - d) / 2, py + (tile - d) / 2, d, d, Ink::Black);
          break;
        }
        case '.': {  // dot-grid board: one small dot per empty cell
          const int d = tile >= 16 ? 3 : 2;
          t.fill(px + (tile - d) / 2, py + (tile - d) / 2, d, d, Ink::Black);
          break;
        }
        case 'H': {  // snake head: solid square with a hollow centre
          t.fill(px, py, tile, tile, Ink::Black);
          const int hole = tile / 3 > 2 ? tile / 3 : 2;
          t.fill(px + (tile - hole) / 2, py + (tile - hole) / 2, hole, hole, Ink::White);
          break;
        }
        case 'O': {  // round food: filled disc
          const int r2x = tile * 3 / 5;  // diameter
          const int rr = r2x / 2 > 1 ? r2x / 2 : 1;
          const int cx2 = 2 * px + tile, cy2 = 2 * py + tile;  // centre, doubled
          for (int yy = -rr; yy < rr; yy++) {
            int half = 0;
            while ((half + 1) * (half + 1) + (2 * yy + 1) * (2 * yy + 1) / 4 <= rr * rr) half++;
            if (half > 0) t.fill((cx2 / 2) - half, (cy2 / 2) + yy, 2 * half, 1, Ink::Black);
          }
          break;
        }
        case '*': {
          int th = tile / 6;
          if (th < 2) th = 2;
          if (th > tile) th = tile;
          const int len = tile * 3 / 4 > th ? tile * 3 / 4 : th;
          const int cx = px + (tile - th) / 2, cy = py + (tile - th) / 2;
          t.fill(px + (tile - len) / 2, cy, len, th, Ink::Black);
          t.fill(cx, py + (tile - len) / 2, th, len, Ink::Black);
          break;
        }
        default:
          if (ch >= '0' && ch <= '9') {
            char s[2] = {ch, 0};
            t.text(px + (tile - t.text_width(s, Font::Small)) / 2, py + (tile - t.line_h(Font::Small)) / 2, s,
                   Font::Small);
          }
          break;
      }
    }
}

int hand_per_row(int width) {
  const int n = (width + CARD_GAP) / (CARD_W + CARD_GAP);
  return n < 1 ? 1 : n;
}

int hand_height(int ncards, int width) {
  if (ncards < 1) return 0;
  const int per = hand_per_row(width);
  const int rows = (ncards + per - 1) / per;
  return rows * CARD_H + (rows - 1) * CARD_GAP;
}

namespace {
// 9x9 suit glyphs, order S H D C. '#' = ink.
const char* const kSuit[4][9] = {
    {"....#....", "...###...", "..#####..", ".#######.", "#########", "#########", "##.###.##", "....#....", "...###..."},
    {".##...##.", "####.####", "#########", "#########", "#########", ".#######.", "..#####..", "...###...", "....#...."},
    {"....#....", "...###...", "..#####..", ".#######.", "#########", ".#######.", "..#####..", "...###...", "....#...."},
    {"...###...", "..#####..", "...###...", ".###.###.", "#########", "#########", ".###.###.", "....#....", "..#####.."}};

void draw_suit(gfx::Target& t, int x, int y, int scale, int suit, Ink ink) {
  for (int r = 0; r < 9; r++)
    for (int c = 0; c < 9; c++)
      if (kSuit[suit][r][c] == '#') t.fill(x + c * scale, y + r * scale, scale, scale, ink);
}

int suit_index(char c) {
  switch (c) {
    case 'S': return 0;
    case 'H': return 1;
    case 'D': return 2;
    case 'C': return 3;
    default: return -1;
  }
}

void draw_card(gfx::Target& t, int x, int y, const char* code, int len) {
  t.fill(x, y, CARD_W, CARD_H, Ink::White);
  t.frame(x, y, CARD_W, CARD_H, 2);
  if (len == 2 && code[0] == '?' && code[1] == '?') {  // face down
    t.fill(x + 6, y + 6, CARD_W - 12, CARD_H - 12, Ink::Gray);
    t.frame(x + 6, y + 6, CARD_W - 12, CARD_H - 12, 1);
    return;
  }
  const int suit = suit_index(code[len - 1]);
  char rank[4] = {};
  const int rl = (suit >= 0 ? len - 1 : len) > 3 ? 3 : (suit >= 0 ? len - 1 : len);
  memcpy(rank, code, (size_t)rl);
  t.text(x + 6, y + 4, rank, Font::Bold);
  if (suit >= 0) {
    const Ink ink = (suit == 1 || suit == 2) ? Ink::Gray : Ink::Black;  // red suits in gray on the 1-bit panel
    draw_suit(t, x + (CARD_W - 27) / 2, y + CARD_H - 27 - 10, 3, suit, ink);
  }
}
}  // namespace

void draw_hand(gfx::Target& t, int x, int y, int width, const char* cards) {
  if (!cards) return;
  const int per = hand_per_row(width);
  // Count and split.
  const char* p = cards;
  int idx = 0;
  int total = 0;
  for (const char* q = cards; *q;) {
    while (*q == ' ') q++;
    if (!*q) break;
    while (*q && *q != ' ') q++;
    total++;
  }
  while (*p) {
    while (*p == ' ') p++;
    if (!*p) break;
    const char* e = p;
    while (*e && *e != ' ') e++;
    const int row = idx / per, col = idx % per;
    const int in_row = (total - row * per) < per ? (total - row * per) : per;
    const int row_w = in_row * CARD_W + (in_row - 1) * CARD_GAP;
    const int rx = x + (width - row_w) / 2 + col * (CARD_W + CARD_GAP);
    draw_card(t, rx, y + row * (CARD_H + CARD_GAP), p, (int)(e - p));
    idx++;
    p = e;
  }
}

}  // namespace widgets

// ---------------- 2. FreeInkUI wrappers ----------------

static fu::Orientation orientation() {
  return board::UI_ORIENTATION == board::UiOrientation::Portrait ? fu::Orientation::Portrait
                                                                 : fu::Orientation::PortraitInverted;
}

Canvas::Canvas(uint8_t* fb) : fb_(fb), t_(fb, gfx::NATIVE_W, gfx::NATIVE_H, gfx::NATIVE_STRIDE, orientation()) {
  t_.setFont(fu::FONT_SLOT_SMALL, fu::kJetBrains16Font);
  t_.setFont(fu::FONT_SLOT_BODY, fu::kJetBrains20Font);
  t_.setFont(fu::FONT_SLOT_TITLE, fu::kJetBrains20BoldFont);
  static ::ui::PunctFallback pfb;  // curly quotes, dashes, special spaces (punct_fallback.h)
  static bool init = false;
  if (!init) {
    init = true;
    pfb.add(fu::kJetBrains16Font);
    pfb.add(fu::kJetBrains20Font);
  }
  t_.setGlyphFallback(&pfb);
  dev_.width = gfx::W;
  dev_.height = gfx::H;
  dev_.hasTouch = false;
  dev_.hasButtons = true;
  dev_.minTouchSize = 44;
}

void Canvas::clear() { t_.fill(fu::Rect{0, 0, gfx::W, gfx::H}, fu::Paint::solid(fu::Color::White)); }

// ---- ListView ----
namespace {
int row_height(Canvas& c) { return c.target().lineHeight(fu::FONT_SLOT_BODY) + 16; }

struct RowCtx {
  const ListView* v;
  ListView::RowFn fn;
  void* ctx;
};
void provide_row(void* p, uint16_t i, fu::ListItem& item) {
  RowCtx* rc = (RowCtx*)p;
  ListView::Row r;
  if (rc->fn) rc->fn(rc->ctx, i, &r);
  item.label = r.label ? r.label : "";
  item.value = r.value;
}
}  // namespace

void ListView::set(int count, RowFn fn, void* ctx) {
  count_ = count < 0 ? 0 : count;
  fn_ = fn;
  ctx_ = ctx;
  if (sel_ >= count_) sel_ = count_ ? count_ - 1 : 0;
  if (top_ > sel_) top_ = sel_;
}

void ListView::select(int i) {
  if (count_ == 0) return;
  sel_ = i < 0 ? 0 : (i >= count_ ? count_ - 1 : i);
}

bool ListView::key(input::Key k) {
  if (count_ == 0) return false;
  int n = sel_;
  switch (k) {
    case input::Key::Prev:
    case input::Key::Left: n = sel_ == 0 ? count_ - 1 : sel_ - 1; break;
    case input::Key::Next:
    case input::Key::Right: n = sel_ == count_ - 1 ? 0 : sel_ + 1; break;
    default: return false;
  }
  const bool changed = n != sel_;
  sel_ = n;
  return changed;
}

int ListView::visible_rows(int h, Canvas& c) const {
  return fu::listVisibleRows(fu::Rect{0, 0, gfx::W, (int16_t)h}, (int16_t)row_height(c), 0);
}

void ListView::draw(Canvas& c, int x, int y, int w, int h) {
  if (count_ == 0) return;
  const fu::Rect rect{(int16_t)x, (int16_t)y, (int16_t)w, (int16_t)h};
  const int rows = visible_rows(h, c);
  top_ = fu::listTopIndexFor((int16_t)sel_, (uint16_t)top_, (uint16_t)rows, (uint16_t)count_);
  fu::InteractionBuffer<8> inter;
  fu::InputSnapshot in;
  fu::Frame<8> frame(c.target(), c.device(), in, inter);
  RowCtx rc{this, fn_, ctx_};
  fu::ListProps p;
  p.count = (uint16_t)count_;
  p.rowProvider = provide_row;
  p.rowProviderCtx = &rc;
  p.topIndex = (uint16_t)top_;
  p.selectedIndex = (int16_t)sel_;
  p.rowHeight = (int16_t)row_height(c);
  p.labelText.font = fu::FONT_SLOT_BODY;
  p.valueText.font = fu::FONT_SLOT_SMALL;
  p.rowStyles = fu::defaultListRowStyles();
  p.separatorPaint = fu::Paint::dither(fu::Color::LightGray);
  fu::list(frame, rect, p);
}

// ---- Dialog ----
void Dialog::open(const char* title, const char* message, const char* const* options, int n, int initial) {
  title_ = title;
  message_ = message;
  n_ = n < 0 ? 0 : (n > MAX_OPTIONS ? MAX_OPTIONS : n);
  for (int i = 0; i < n_; i++) opts_[i] = options[i];
  sel_ = initial >= 0 && initial < n_ ? initial : 0;
}

Dialog::Result Dialog::key(input::Key k) {
  Result r;
  if (n_ == 0) return r;
  switch (k) {
    case input::Key::Left:
    case input::Key::Prev: sel_ = sel_ == 0 ? n_ - 1 : sel_ - 1; break;
    case input::Key::Right:
    case input::Key::Next: sel_ = sel_ == n_ - 1 ? 0 : sel_ + 1; break;
    case input::Key::Ok: r.kind = Kind::Chosen; r.index = sel_; break;
    case input::Key::Back: r.kind = Kind::Cancel; break;
    default: break;
  }
  return r;
}

void Dialog::draw(Canvas& c) {
  fu::DialogOption opt[MAX_OPTIONS];
  for (int i = 0; i < n_; i++) {
    opt[i].label = opts_[i];
    opt[i].action = (fu::ActionId)(1 + i);
    opt[i].value = (int16_t)i;
    opt[i].state = i == sel_ ? fu::StateSelected : fu::StateNormal;
  }
  fu::OptionDialogProps p;
  p.title = title_;
  p.message = message_;
  p.options = opt;
  p.optionCount = (uint8_t)n_;
  p.titleText.font = fu::FONT_SLOT_TITLE;
  p.messageText.font = fu::FONT_SLOT_BODY;
  p.messageText.maxLines = 6;
  p.buttonText.font = fu::FONT_SLOT_BODY;
  p.buttonText.align = fu::TextAlign::Center;
  p.buttonHeight = 48;
  p.verticalOptions = n_ > 2;
  p.dimBackground = true;
  const int dw = 416;
  const int dh = fu::optionDialogHeight(c.target(), p, (int16_t)dw);
  fu::InteractionBuffer<8> inter;
  fu::InputSnapshot in;
  fu::Frame<8> frame(c.target(), c.device(), in, inter);
  fu::optionDialog(frame, fu::centeredRect(frame.screen(), fu::Size{(int16_t)dw, (int16_t)dh}), p);
}

// ---- Keyboard ----
void Keyboard::open(const char* prompt, const char* initial, size_t max_len, bool number_row) {
  prompt_ = prompt ? prompt : "";
  max_len_ = max_len < TEXT_CAP - 1 ? max_len : TEXT_CAP - 1;
  len_ = 0;
  text_[0] = 0;
  if (initial) {
    const size_t n = strlen(initial);
    if (n <= max_len_) {
      memcpy(text_, initial, n + 1);
      len_ = n;
    }
  }
  shifted_ = symbols_ = false;
  masked_ = revealing_ = false;
  number_row_ = number_row;
  nav_.reset();
  rebuild();
}

void Keyboard::rebuild() {
  layout_ = &fu::buildKeyboardLayout(buf_, fu::KeyboardLayoutId::QwertyEn, shifted_, symbols_, number_row_, false);
  nav_.clamp(*layout_);
}

const fu::KeyboardLayout& Keyboard::layout() {
  if (!layout_) rebuild();
  return *layout_;
}

const fu::KeyboardKey* Keyboard::focused_key() { return nav_.selected(layout()); }

const char* Keyboard::focused_output() {
  const fu::KeyboardKey* k = nav_.selected(layout());
  return k ? fu::keyboardOutputFor(layout(), k->value) : nullptr;
}

Keyboard::Result Keyboard::key(input::Key k, bool held) {
  const fu::KeyboardLayout& l = layout();
  // An arrow key already moved on key-down (input::Keys): its hold adds nothing.
  if (held && input::press_on_down(k)) return Result::None;
  switch (k) {
    case input::Key::Back: return Result::Cancel;
    case input::Key::Left: nav_.moveCol(l, -1); return Result::Changed;
    case input::Key::Right: nav_.moveCol(l, 1); return Result::Changed;
    case input::Key::Prev: nav_.moveRow(l, -1); return Result::Changed;
    case input::Key::Next: nav_.moveRow(l, 1); return Result::Changed;
    case input::Key::Ok: break;
    default: return Result::None;
  }
  const fu::KeyboardKey* sel = nav_.selected(l);
  if (!sel) return Result::None;
  const fu::KeyboardActivation a = fu::keyboardActivationFor(l, sel->value, held);
  switch (a.kind) {
    case fu::KeyboardActivationKind::Text: {
      const size_t n = a.text ? strlen(a.text) : 0;
      if (n == 0 || len_ + n > max_len_) return Result::None;
      memcpy(text_ + len_, a.text, n);  // copied before any further alternate lookup reuses the static buffer
      len_ += n;
      text_[len_] = 0;
      revealing_ = true;
      typed_ms_ = hal::clock::millis();
      if (shifted_) {
        shifted_ = false;
        rebuild();
      }
      return Result::Changed;
    }
    case fu::KeyboardActivationKind::Shift: shifted_ = !shifted_; rebuild(); return Result::Changed;
    case fu::KeyboardActivationKind::Mode: symbols_ = !symbols_; shifted_ = false; rebuild(); return Result::Changed;
    case fu::KeyboardActivationKind::Delete:
      if (len_ == 0) return Result::None;
      len_ = held ? 0 : fu::utf8PreviousBoundary(text_, len_, len_);
      text_[len_] = 0;
      revealing_ = false;
      return Result::Changed;
    case fu::KeyboardActivationKind::Submit: return Result::Submit;
    default: return Result::None;
  }
}

Keyboard::MaskedView Keyboard::masked_view() const {
  MaskedView v = {0, {0, 0, 0, 0, 0}};
  size_t last_start = 0;
  for (size_t i = 0; i < len_; i++)
    if (((unsigned char)text_[i] & 0xC0) != 0x80) {
      last_start = i;
      v.chars++;
    }
  if (revealing_ && v.chars > 0) {
    const size_t n = len_ - last_start;
    if (n < sizeof v.last) {
      memcpy(v.last, text_ + last_start, n);
      v.last[n] = 0;
    }
  }
  return v;
}

Keyboard::Result Keyboard::tick() {
  if (!masked_ || !revealing_) return Result::None;
  if ((uint32_t)(hal::clock::millis() - typed_ms_) < kRevealMs) return Result::None;
  revealing_ = false;
  return Result::Changed;
}

void Keyboard::draw(Canvas& c, int top, bool footer) {
  c.clear();
  const fu::KeyboardLayout& l = layout();
  fu::InteractionBuffer<64> inter;
  fu::InputSnapshot in;
  fu::Frame<64> frame(c.target(), c.device(), in, inter);

  fu::TextStyle ps;
  ps.font = fu::FONT_SLOT_TITLE;
  c.target().text(fu::Rect{16, (int16_t)(16 + top), gfx::W - 32, 34}, prompt_, ps);

  if (masked_) {
    // Dots instead of text: a bordered box, one dot per character, the revealed last character drawn as itself.
    gfx::Target t(c.fb());
    const int bx = 16, by = 60 + top, bw = gfx::W - 32, bh = 52;
    t.frame(bx, by, bw, bh, 2);
    const MaskedView v = masked_view();
    constexpr int kPitch = 16, kDot = 8;
    const int fit = (bw - 24) / kPitch;  // longer passwords show their last `fit` characters
    const int first = v.chars > fit ? v.chars - fit : 0;
    const int dots = v.chars - (v.last[0] ? 1 : 0);
    int x = bx + 14;
    for (int i = first; i < v.chars; i++, x += kPitch) {
      if (i < dots) {
        t.fill(x + 2, by + bh / 2 - kDot / 2 + 1, kDot - 4, kDot - 2, gfx::Ink::Black);  // a rounded dot: a plus of two bars
        t.fill(x + 1, by + bh / 2 - kDot / 2 + 2, kDot - 2, kDot - 4, gfx::Ink::Black);
      } else {
        const int tw = t.text_width(v.last, gfx::Font::Body);
        t.text(x + (kDot - tw) / 2, by + (bh - t.line_h(gfx::Font::Body)) / 2, v.last, gfx::Font::Body);
      }
    }
  } else {
    fu::TextFieldProps tf;
    tf.text = text_;
    tf.textStyle.font = fu::FONT_SLOT_BODY;
    tf.cursor = (uint16_t)len_;
    tf.cursorVisible = true;
    tf.styles = fu::defaultThemeTokens().textField;  // white box with a border (the selected style is inverted)
    textField(frame, fu::Rect{16, (int16_t)(60 + top), gfx::W - 32, 52}, tf);
  }

  fu::QwertyKeyboardProps kp;
  kp.keyAction = 1;
  kp.shiftAction = 2;
  kp.modeAction = 3;
  kp.deleteAction = 4;
  kp.okAction = 5;
  kp.layout = fu::KeyboardLayoutId::QwertyEn;
  kp.shifted = shifted_;
  kp.symbols = symbols_;
  kp.numberRow = number_row_;
  kp.selectedIndex = nav_.logicalIndex(l);
  kp.labelText.font = fu::FONT_SLOT_BODY;
  kp.labelText.align = fu::TextAlign::Center;
  kp.controlText.font = fu::FONT_SLOT_SMALL;
  kp.controlText.align = fu::TextAlign::Center;
  kp.altText.font = fu::FONT_SLOT_SMALL;
  kp.altText.align = fu::TextAlign::Right;
  const int kh = fu::keyboardPreferredHeight(gfx::W, l.rowCount);
  const int ky = gfx::H - kh - 40;
  fu::qwertyKeyboard(frame, fu::Rect{0, (int16_t)ky, gfx::W, (int16_t)kh}, kp);

  if (!footer) return;
  gfx::Target t(c.fb());
  widgets::draw_footer(t, "Ok type   Hold Ok alternate   Back cancel");
}

Keyboard& lazy_keyboard(Keyboard*& slot) {
  if (!slot) slot = new Keyboard();
  return *slot;
}

Keyboard& shared_keyboard() {
  static Keyboard* slot = nullptr;
  return lazy_keyboard(slot);
}

}  // namespace ui
