// Display-list renderer (plan 2.4, 3.1): flow layout, top to bottom, no coordinates in the list. Draws into a native
// framebuffer through gfx::Target (so FreeInkUI fonts and the orientation transform), scrolls the content band so the
// selected item stays visible, and keeps the fixed status line and footer outside the scrolling band.
// Portable: no Arduino or SDK hardware includes.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "gfx/sbm.h"
#include "gfx/target.h"
#include "ui/dl.h"

namespace ui {

struct RenderInfo {
  int content_h = 0;        // total flow height
  int view_top = 0;         // first logical row of the scrolling band
  int view_h = 0;           // band height
  int scroll = 0;           // scroll offset used (pass back into the next render to keep the window stable)
  bool has_selected = false;
  int sel_top = 0, sel_bottom = 0;  // selected item, content coordinates
  bool selected_visible = false;
};

// Resolves `ui.picture(name)` to parsed art (the loader owns the buffer and may cache). Without a loader, or when it
// returns null, a framed placeholder with the name is drawn.
using PictureLoader = const gfx::Sbm* (*)(const char* name);
void set_picture_loader(PictureLoader loader);

// Optional override of the scrolling band (logical rows): content lives in [top, bottom) instead of the widget
// status/footer geometry. Used when chrome bars are painted over the frame afterwards.
struct Band {
  int top, bottom;
};

// Clears the framebuffer and draws the whole list. `scroll` is the previous offset.
RenderInfo render(const DisplayList& dl, uint8_t* native_fb, int scroll = 0, const Band* band = nullptr);

// Number of lines `text` wraps to at `width` px (explicit '\n' breaks; words wrap, over-long words break by
// character). The same routine the renderer uses.
int wrap_lines(gfx::Target& t, const char* text, gfx::Font f, int width);

}  // namespace ui
