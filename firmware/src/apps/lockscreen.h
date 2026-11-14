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

}  // namespace lockscreen
}  // namespace apps
