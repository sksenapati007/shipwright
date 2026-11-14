#include <climits>
#include "ui/dl_render.h"

#include <string.h>

#include "gfx/icons.h"
#include "qrcodegen.h"
#include "ui/widgets.h"

namespace ui {
namespace {

using gfx::Font;
using gfx::Ink;
namespace W = widgets;

PictureLoader g_loader = nullptr;

constexpr int MARGIN = 16;
constexpr int CW = gfx::W - 2 * MARGIN;  // content width
constexpr int PAD_TOP = 8;
constexpr int QR_BOX = 320;
constexpr int GRID_MAX_H = 540;

// ---- word wrap ----
typedef void (*EmitFn)(void* ctx, const char* line, int len);

int utf8_len(const char* p, size_t left) {
  const uint8_t c = (uint8_t)*p;
  int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
  return (size_t)n > left ? (int)left : n;
}

int width_of(gfx::Target& t, const char* s, size_t n, Font f) {
  char tmp[256];
  if (n > sizeof tmp - 1) n = sizeof tmp - 1;
  memcpy(tmp, s, n);
  tmp[n] = 0;
  return t.text_width(tmp, f);
}

int wrap_para(gfx::Target& t, const char* p, size_t plen, Font f, int width, EmitFn emit, void* ctx) {
  if (plen == 0) {
    emit(ctx, "", 0);
    return 1;
  }
  char line[256];
  size_t ll = 0;
  int n = 0;
  size_t i = 0;
  while (i < plen) {
    size_t j = i;
    while (j < plen && p[j] != ' ') j++;
    const size_t wl = j - i;
    if (wl == 0) {  // run of spaces at the start of a line
      i = j + 1;
      continue;
    }
    const size_t need = ll + (ll ? 1 : 0) + wl;
    bool fits = false;
    if (need < sizeof line) {
      char cand[256];
      size_t cl = 0;
      if (ll) {
        memcpy(cand, line, ll);
        cl = ll;
        cand[cl++] = ' ';
      }
      memcpy(cand + cl, p + i, wl);
      cl += wl;
      if (width_of(t, cand, cl, f) <= width) {
        memcpy(line, cand, cl);
        ll = cl;
        fits = true;
      }
    }
    if (fits) {
      i = j;
      while (i < plen && p[i] == ' ') i++;
      continue;
    }
    if (ll > 0) {  // flush, retry the word on a fresh line
      emit(ctx, line, (int)ll);
      n++;
      ll = 0;
      continue;
    }
    // A single word wider than the line: take as many characters as fit (at least one).
    size_t take = 0;
    while (take < wl) {
      const int cl = utf8_len(p + i + take, wl - take);
      if (take + (size_t)cl >= sizeof line) break;
      if (take > 0 && width_of(t, p + i, take + (size_t)cl, f) > width) break;
      take += (size_t)cl;
    }
    memcpy(line, p + i, take);
    emit(ctx, line, (int)take);
    n++;
    i += take;
  }
  if (ll > 0) {
    emit(ctx, line, (int)ll);
    n++;
  }
  return n ? n : 1;
}

int wrap_all(gfx::Target& t, const char* s, Font f, int width, EmitFn emit, void* ctx) {
  if (!s) s = "";
  int lines = 0;
  const char* p = s;
  for (;;) {
    const char* nl = strchr(p, '\n');
    const size_t plen = nl ? (size_t)(nl - p) : strlen(p);
    lines += wrap_para(t, p, plen, f, width, emit, ctx);
    if (!nl) break;
    p = nl + 1;
  }
  return lines;
}

void emit_none(void*, const char*, int) {}

struct DrawCtx {
  gfx::Target* t;
  int x, y, w, step;
  Font f;
  bool center;
};
void emit_draw(void* c, const char* line, int len) {
  DrawCtx* d = (DrawCtx*)c;
  char tmp[256];
  if (len > (int)sizeof tmp - 1) len = (int)sizeof tmp - 1;
  memcpy(tmp, line, (size_t)len);
  tmp[len] = 0;
  int x = d->x;
  if (d->center) x += (d->w - d->t->text_width(tmp, d->f)) / 2;
  if (len) d->t->text(x, d->y, tmp, d->f);
  d->y += d->step;
}

// ---- layout ----
struct Metrics {
  int heading_step, para_step, note_step, item_h;
};

Metrics metrics(gfx::Target& t) {
  Metrics m;
  m.heading_step = t.line_h(Font::Bold);
  m.para_step = t.line_h(Font::Body) + 2;
  m.note_step = t.line_h(Font::Small);
  m.item_h = t.line_h(Font::Body) + 16;
  return m;
}

int qr_px(const char* text, int box) {
  uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
  uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
  if (!qrcodegen_encodeText(text, temp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                            qrcodegen_Mask_AUTO, true))
    return 0;
  const int modules = qrcodegen_getSize(qr) + 2 * gfx::QR_QUIET;
  const int scale = box / modules;
  return scale < 1 ? 0 : modules * scale;
}

int grid_tile_for(const DisplayList& dl, const Entry& e, gfx::Target& t, int* banner_h) {
  *banner_h = e.s1 != NO_STR ? t.line_h(Font::Bold) + 8 : 0;
  return W::grid_tile(e.a, e.b, CW, GRID_MAX_H - *banner_h);
  (void)dl;
}

int entry_height(const DisplayList& dl, const Entry& e, gfx::Target& t, const Metrics& m) {
  switch (e.op) {
    case Op::Heading: return wrap_all(t, dl.str(e.s0), Font::Bold, CW, emit_none, nullptr) * m.heading_step + 10;
    case Op::Para: return wrap_all(t, dl.str(e.s0), Font::Body, CW, emit_none, nullptr) * m.para_step + 6;
    case Op::Note: return wrap_all(t, dl.str(e.s0), Font::Small, CW, emit_none, nullptr) * m.note_step + 4;
    case Op::Item: return m.item_h + 2;
    case Op::Divider: return 13;
    case Op::Space: return e.a;
    case Op::Picture: {
      const gfx::Sbm* s = g_loader ? g_loader(dl.str(e.s0)) : nullptr;
      return (s ? s->h : 96) + 8;
    }
    case Op::Qr: return QR_BOX + 8;
    case Op::Grid: {
      int bh;
      const int tile = grid_tile_for(dl, e, t, &bh);
      return bh + W::grid_px_h(e.b, tile) + 8;
    }
    case Op::Hand: {
      int h = W::hand_height(e.a, CW) + 8;
      if (e.s1 != NO_STR) h += t.line_h(Font::Small) + 4;
      return h;
    }
    default: return 0;  // Align, Status, Footer
  }
}

void fit_text(gfx::Target& t, char* out, size_t cap, const char* s, Font f, int maxw) {
  size_t n = strlen(s);
  if (n >= cap) n = cap - 1;
  memcpy(out, s, n);
  out[n] = 0;
  if (t.text_width(out, f) <= maxw) return;
  while (n > 0) {
    // drop one UTF-8 character, then test with ".."
    do { n--; } while (n > 0 && ((uint8_t)out[n] & 0xC0) == 0x80);
    if (n + 3 >= cap) continue;
    out[n] = '.';
    out[n + 1] = '.';
    out[n + 2] = 0;
    if (t.text_width(out, f) <= maxw) return;
  }
  out[0] = 0;
}

void draw_item(gfx::Target& t, const DisplayList& dl, const Entry& e, int y, const Metrics& m) {
  const int x = 8, w = gfx::W - 16, h = m.item_h;
  const bool sel = e.flags & F_SELECTED;
  const Ink fg = sel ? Ink::White : Ink::Black;
  if (sel) t.fill(x, y, w, h, Ink::Black);
  int lx = x + 12;
  if (e.s2 != NO_STR) {  // icon badge: pixelarticons glyph, else first letter of the icon name
    const int bs = h - 12;
    // ponytail: built-in glyphs only; per-ship .sbm icons are not drawn here, letter badge fallback.
    if (!sel) t.frame(x + 8, y + 6, bs, bs, 2);
    const gfx::Icon* ic = gfx::icon(dl.str(e.s2));
    if (ic && bs >= gfx::ICON_PX) {
      if (sel) t.fill(x + 8, y + 6, bs, bs, Ink::White);  // ink-only icon: white tile keeps it visible on the black row
      gfx::draw_icon(t, x + 8 + (bs - gfx::ICON_PX) / 2, y + 6 + (bs - gfx::ICON_PX) / 2, ic, 1);
    } else {
      char ch[2] = {dl.str(e.s2)[0], 0};
      if (ch[0] >= 'a' && ch[0] <= 'z') ch[0] = (char)(ch[0] - 32);
      t.text(x + 8 + (bs - t.text_width(ch, Font::Small)) / 2, y + 6 + (bs - t.line_h(Font::Small)) / 2, ch,
             Font::Small, fg);
    }
    lx = x + 8 + bs + 10;
  }
  int vw = 0;
  const char* value = dl.str(e.s1);
  if (value) vw = t.text_width(value, Font::Small) + 12;
  char buf[256];
  fit_text(t, buf, sizeof buf, dl.str(e.s0), Font::Body, x + w - 12 - vw - lx);
  t.text(lx, y + (h - t.line_h(Font::Body)) / 2, buf, Font::Body, fg);
  if (value) {
    fit_text(t, buf, sizeof buf, value, Font::Small, 200);
    t.text(x + w - 12 - t.text_width(buf, Font::Small), y + (h - t.line_h(Font::Small)) / 2, buf, Font::Small, fg);
  }
  if (!sel) t.fill(x + 8, y + h, w - 16, 1, Ink::Black);  // hairline between rows (solid 1-bit: no dither on the panel)
}

}  // namespace

void set_picture_loader(PictureLoader loader) { g_loader = loader; }

int wrap_lines(gfx::Target& t, const char* text, Font f, int width) {
  return wrap_all(t, text, f, width, emit_none, nullptr);
}

RenderInfo render(const DisplayList& dl, uint8_t* fb, int scroll, const Band* band) {
  gfx::Target t(fb);
  const Metrics m = metrics(t);
  RenderInfo info;

  const Entry* status = nullptr;
  const Entry* footer = nullptr;
  int ys[budget::DL_MAX_ENTRIES], hs[budget::DL_MAX_ENTRIES];
  int y = 0;
  int sel = -1;
  const size_t n = dl.count();
  for (size_t i = 0; i < n; i++) {
    const Entry& e = dl.at(i);
    if (e.op == Op::Status) status = &e;
    if (e.op == Op::Footer) footer = &e;
    ys[i] = y;
    hs[i] = entry_height(dl, e, t, m);
    y += hs[i];
    if (e.op == Op::Item && (e.flags & F_SELECTED) && sel < 0) sel = (int)i;
  }
  info.content_h = y;
  info.view_top = band ? band->top : (status ? W::STATUS_H : 0) + PAD_TOP;
  const int view_bottom = band ? band->bottom : footer ? gfx::H - W::FOOTER_H : gfx::H;
  info.view_h = view_bottom - info.view_top;
  if (info.view_h < 1) info.view_h = 1;

  const int max_scroll = info.content_h > info.view_h ? info.content_h - info.view_h : 0;
  if (sel >= 0) {
    info.has_selected = true;
    info.sel_top = ys[sel];
    info.sel_bottom = ys[sel] + hs[sel];
    if (info.sel_bottom <= info.view_h) scroll = 0;  // everything down to the selection fits: show from the top
    else if (info.sel_top < scroll) scroll = info.sel_top;
    else if (info.sel_bottom > scroll + info.view_h) scroll = info.sel_bottom - info.view_h;
  }
  if (scroll > max_scroll) scroll = max_scroll;
  if (scroll < 0) scroll = 0;
  info.scroll = scroll;
  if (sel >= 0) info.selected_visible = info.sel_top >= scroll && info.sel_bottom <= scroll + info.view_h;

  t.clear();
  Align align = Align::Left;
  for (size_t i = 0; i < n; i++) {
    const Entry& e = dl.at(i);
    if (e.op == Op::Align) {
      align = (Align)e.a;
      continue;
    }
    const int top = info.view_top + ys[i] - scroll;
    const int h = hs[i];
    if (h == 0 || top + h <= info.view_top || top >= view_bottom) continue;
    const bool center = align == Align::Center;
    switch (e.op) {
      case Op::Heading: {
        DrawCtx d{&t, MARGIN, top, CW, m.heading_step, Font::Bold, center};
        wrap_all(t, dl.str(e.s0), Font::Bold, CW, emit_draw, &d);
        break;
      }
      case Op::Para: {
        DrawCtx d{&t, MARGIN, top, CW, m.para_step, Font::Body, center};
        wrap_all(t, dl.str(e.s0), Font::Body, CW, emit_draw, &d);
        break;
      }
      case Op::Note: {
        DrawCtx d{&t, MARGIN, top, CW, m.note_step, Font::Small, center};
        wrap_all(t, dl.str(e.s0), Font::Small, CW, emit_draw, &d);
        break;
      }
      case Op::Item: draw_item(t, dl, e, top, m); break;
      case Op::Divider: t.hline(MARGIN, top + 6, CW, 1); break;
      case Op::Picture: {
        const gfx::Sbm* s = g_loader ? g_loader(dl.str(e.s0)) : nullptr;
        if (s) {
          gfx::sbm_draw(t, (gfx::W - s->w) / 2, top, *s);
        } else {
          t.frame((gfx::W - 96) / 2, top, 96, 96, 2);
          const char* nm = dl.str(e.s0);
          t.text((gfx::W - t.text_width(nm, Font::Small)) / 2, top + 40, nm, Font::Small);
        }
        break;
      }
      case Op::Qr: {
        const char* txt = dl.str(e.s0);
        const int px = qr_px(txt, QR_BOX);
        if (px > 0) gfx::qr_draw(t, (gfx::W - px) / 2, top, QR_BOX, txt);
        else t.frame((gfx::W - QR_BOX) / 2, top, QR_BOX, QR_BOX, 2);
        break;
      }
      case Op::Grid: {
        int bh;
        const int tile = grid_tile_for(dl, e, t, &bh);
        if (bh) {
          const char* b = dl.str(e.s1);
          t.text((gfx::W - t.text_width(b, Font::Bold)) / 2, top, b, Font::Bold);
        }
        W::draw_grid(t, (gfx::W - W::grid_px_w(e.a, tile)) / 2, top + bh, tile, e.a, e.b, dl.str(e.s0));
        break;
      }
      case Op::Hand: {
        W::draw_hand(t, MARGIN, top, CW, dl.str(e.s0));
        if (e.s1 != NO_STR) {
          const char* lb = dl.str(e.s1);
          t.text((gfx::W - t.text_width(lb, Font::Small)) / 2, top + W::hand_height(e.a, CW) + 6, lb, Font::Small);
        }
        break;
      }
      default: break;
    }
  }

  // Scroll indicator inside the band.
  if (info.content_h > info.view_h) {
    const int track_x = gfx::W - 6;
    t.fill(track_x + 1, info.view_top, 1, info.view_h, Ink::Black);  // 1 px solid track; the thumb is 3 px wide
    int th = info.view_h * info.view_h / info.content_h;
    if (th < 12) th = 12;
    const int ty = info.view_top + (info.view_h - th) * scroll / max_scroll;
    t.fill(track_x, ty, 3, th, Ink::Black);
  }

  // Fixed bands last: they cover any content that scrolled underneath.
  if (status) W::draw_status(t, dl.str(status->s0));
  if (footer) W::draw_footer(t, dl.str(footer->s0));
  return info;
}

}  // namespace ui
