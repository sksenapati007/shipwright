// Browser (plan 5, Phase 5, task 5D): text-only web pages on the shell stack. A page is fetched through hal::net,
// converted to plain text with numbered links (text/html2text), cached under /cache/web/<url-hash8>.txt (+ .lnk, and
// the recent-pages index /cache/web/index.txt) and shown through a reader::Session over that .txt, so it reads with
// the reader's font, size and spacing settings and pages through reader/pager. No renderer of its own.
//
// Screens (Phase 4.5 chrome): Home (address row, bookmarks, recent pages), Page (top bar = page title, hint bar
// "back  links  prev  next", status line "cached" when the text came from the cache), Links (bookmark / address /
// reload / the numbered links), Address entry (keyboard), Error. Keys on a page: Next/Right and Prev/Left turn pages,
// Ok opens the links, held Ok opens the address entry, Back goes back in the history (or Home).
// Portable: only hal/* and portable modules.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "reader/session.h"
#include "ui/screen.h"

namespace apps {
namespace browser {

extern const ui::Screen browser_screen;

enum class Mode : uint8_t { Home, Page, Links, Entry, Error };

// Pushes the browser (Home). False when the shell stack is full.
bool open();
// Pushes the browser and loads `url` at once (history starts empty). False when the stack is full or the URL is not
// http(s).
bool open_url(const char* url);

// Default search template (setting browser.search; "%s" is replaced by the percent-encoded query).
constexpr const char* kDefaultSearch = "https://lite.duckduckgo.com/lite/?q=%s";

// What the address entry does with typed text: an http(s) URL is used as is, a bare host ("example.com/x") gets
// https://, anything else (spaces, no dot) is a search through the template. False for empty text or another scheme.
bool url_from_input(const char* text, char* out, size_t cap);

// Cache paths for a page URL: /cache/web/<id8>.txt and .lnk (id8 = crc32 of "url|0").
void cache_path(const char* url, const char* ext, char* out, size_t cap);

// ---- tests ----
void test_submit_address(const char* text);  // what Submit in the address entry does with `text`
void reset();  // forget everything (the shell's own reset does not know this screen)
Mode mode();
const char* url();         // the page on screen (or the one that failed)
const char* page_title();
bool cached();             // the page on screen came from the cache
const char* error_text();
int link_count();
const char* link_url(int i);  // 0-based
int history_depth();
int list_count();          // rows of the Home / Links list
int list_selected();
::reader::Session& session();
::reader::PagePos page_at();

}  // namespace browser
}  // namespace apps
