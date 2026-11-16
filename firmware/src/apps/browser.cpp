#include <new>

#include "hal/power.h"
#include "apps/browser.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "apps/reader.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "net/http_util.h"
#include "reader/pager.h"
#include "sys/fsutil.h"
#include "apps/wifi.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "sys/watchdog.h"
#include "text/html2text.h"
#include "ui/chrome.h"
#include "ui/widgets.h"

namespace apps {
namespace browser {
namespace {

using ::reader::Err;
using ::reader::PagePos;
using ::reader::Position;
using ::reader::Session;

constexpr int HIST_MAX = 8;
constexpr size_t INDEX_MAX = 60;
constexpr size_t MARKS_MAX = 30;
constexpr size_t RECENT_SHOWN = 20;
constexpr size_t HISTORY_LINES = 100;
constexpr size_t FETCH_MAX_BYTES = 8 * budget::MiB;  // transport cap; the 1 MiB input cap lives in Html2Text
constexpr const char* kIndexPath = "/cache/web/index.txt";
constexpr const char* kMarksPath = "/data/browser/bookmarks.txt";
constexpr const char* kHistoryPath = "/data/browser/history.txt";

struct Hist {
  std::string url;
  uint32_t ch = 0;
};
struct Idx {
  std::string hash, title, url;
  int64_t unix = 0;  // when the page was fetched
};
struct Mark {
  std::string url, title;
};
enum Act : uint8_t { kAddress, kMark, kRecent, kAddMark, kReload, kLink };
struct Item {
  std::string label, sub;
  const char* icon = nullptr;
  bool section = false, two_line = false;
  Act act = kAddress;
  int arg = 0;
};

// ponytail: the index, bookmarks, link list and list rows are std::string/std::vector (default heap), a few tens of KB
// at the caps above; upgrade path: fixed PSRAM arenas if the heap check in Diagnostics shows pressure while browsing.
// The session (about 1.9 KB) lives in PSRAM, created on first use: internal RAM is the scarce budget (size gate).
Session& session_obj() {
  static Session* p = nullptr;
  if (!p) {
#ifdef ARDUINO
    void* m = hal::power::psram_alloc(sizeof(Session));
    p = m ? new (m) Session() : new Session();
#else
    p = new Session();  // host: the test HAL frees every PSRAM block on reset, so keep this outside it
#endif
  }
  return *p;
}
#define g_s (session_obj())
Mode g_mode = Mode::Home;
Hist g_hist[HIST_MAX];
int g_hist_n = 0;
std::string g_url, g_title;
char g_err[64] = "";
char g_pending[net::kMaxUrl] = "";  // open_url(): loaded by enter()
bool g_cached = false;
int64_t g_cached_at = 0;  // fetch time of the cached page on screen (0 = unknown)
Position g_cur;
PagePos g_pp;
std::vector<std::string> g_links;
std::vector<Idx> g_index;
bool g_index_loaded = false;
std::vector<Mark> g_marks;
bool g_marks_loaded = false;
std::vector<Item> g_items;
int g_sel = 0, g_scroll = 0;
ui::Keyboard& g_kb_ref() { return ui::shared_keyboard(); }  // shared heap keyboard (8M DRAM move)
Mode g_entry_from = Mode::Home;

// ---------------------------------------------------------------------------------------------- small helpers

void host_of(const char* url, char* out, size_t cap) {
  const char* s = strstr(url, "://");
  s = s ? s + 3 : url;
  size_t n = 0;
  while (s[n] && s[n] != '/' && s[n] != '?' && n + 1 < cap) {
    out[n] = s[n];
    n++;
  }
  out[n] = 0;
}

// The URL without its scheme, for list rows.
const char* short_url(const char* url) {
  const char* s = strstr(url, "://");
  return s ? s + 3 : url;
}

std::string clean_field(const char* s) {
  std::string o;
  for (; *s; s++) o += (*s == '\t' || *s == '\n' || *s == '\r') ? ' ' : *s;
  return o;
}

bool starts_with_nocase(const char* s, const char* prefix) {
  for (; *prefix; s++, prefix++) {
    char a = *s, b = *prefix;
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (a != b) return false;
  }
  return true;
}

void split_lines(const std::string& raw, std::vector<std::string>* out) {
  size_t i = 0;
  while (i < raw.size()) {
    size_t e = raw.find('\n', i);
    if (e == std::string::npos) e = raw.size();
    size_t end = e;
    if (end > i && raw[end - 1] == '\r') end--;
    if (end > i) out->push_back(raw.substr(i, end - i));
    i = e + 1;
  }
}

bool ensure_dir(const char* dir) { return hal::fs::mkdirs(dir); }

// Removes every file directly inside `dir` (best effort; used for the layout cache of a replaced page).
bool rm_cb(void* ctx, const hal::fs::Ent& e) {
  std::vector<std::string>* names = (std::vector<std::string>*)ctx;
  if (!e.dir) names->push_back(e.name);
  return true;
}
void remove_dir_files(const char* dir) {
  std::vector<std::string> names;
  hal::fs::list(dir, rm_cb, &names);
  for (const std::string& n : names) {
    const std::string p = std::string(dir) + "/" + n;
    if (sys::fsutil::path_ok(p.c_str())) hal::fs::remove(p.c_str());
  }
}

// The reader session caches the page layout in /cache/books/<id8>/ keyed by file name and size; a refetch of equal
// size would otherwise show the old layout.
void purge_layout_cache(const char* txt_path) {
  hal::fs::File* f = hal::fs::open(txt_path, "r");
  if (!f) return;
  const uint32_t size = hal::fs::size(f);
  hal::fs::close(f);
  char id[9];
  sys::fsutil::id8(txt_path, size, id);
  char dir[48];
  snprintf(dir, sizeof dir, "/cache/books/%s", id);
  remove_dir_files(dir);
}

// ---------------------------------------------------------------------------------------------- address entry

void pct_encode(const char* s, std::string* out) {
  static const char hex[] = "0123456789ABCDEF";
  for (; *s; s++) {
    const unsigned char c = (unsigned char)*s;
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.' ||
        c == '~') {
      *out += (char)c;
    } else if (c == ' ') {
      *out += '+';
    } else {
      *out += '%';
      *out += hex[c >> 4];
      *out += hex[c & 15];
    }
  }
}

}  // namespace

bool url_from_input(const char* text, char* out, size_t cap) {
  if (out && cap) out[0] = 0;
  if (!text || !out || cap < 16) return false;
  while (*text == ' ') text++;
  std::string t = text;
  while (!t.empty() && t.back() == ' ') t.pop_back();
  if (t.empty()) return false;
  std::string url;
  if (net::is_http_url(t.c_str())) {
    url = t;
  } else if (t.find("://") != std::string::npos || starts_with_nocase(t.c_str(), "mailto:") ||
             starts_with_nocase(t.c_str(), "javascript:") || starts_with_nocase(t.c_str(), "file:")) {
    return false;
  } else if (t.find(' ') == std::string::npos && (t.find('.') != std::string::npos || starts_with_nocase(t.c_str(), "localhost"))) {
    url = "https://" + t;
  } else {
    char tmpl[96];
    sys::settings::get_str("browser.search", tmpl, sizeof tmpl);
    if (!tmpl[0]) snprintf(tmpl, sizeof tmpl, "%s", kDefaultSearch);
    std::string q;
    pct_encode(t.c_str(), &q);
    const char* at = strstr(tmpl, "%s");
    if (at) url = std::string(tmpl, (size_t)(at - tmpl)) + q + (at + 2);
    else url = std::string(tmpl) + q;
  }
  if (!net::is_http_url(url.c_str()) || url.size() >= cap || url.size() >= net::kMaxUrl) return false;
  memcpy(out, url.c_str(), url.size() + 1);
  return true;
}

void cache_path(const char* url, const char* ext, char* out, size_t cap) {
  char id[9];
  sys::fsutil::id8(url, 0, id);
  snprintf(out, cap, "/cache/web/%s%s", id, ext);
}

namespace {

// ---------------------------------------------------------------------------------------------- index, bookmarks

void load_index() {
  g_index.clear();
  g_index_loaded = true;
  std::string raw;
  if (!sys::fsutil::read_file(kIndexPath, raw, 64 * budget::KiB)) return;
  std::vector<std::string> lines;
  split_lines(raw, &lines);
  for (const std::string& l : lines) {
    // hash8 \t unix \t title \t url
    const size_t a = l.find('\t');
    const size_t b = a == std::string::npos ? a : l.find('\t', a + 1);
    const size_t c = b == std::string::npos ? b : l.find('\t', b + 1);
    if (c == std::string::npos || a != 8) continue;
    Idx x;
    x.hash = l.substr(0, a);
    x.unix = atoll(l.substr(a + 1, b - a - 1).c_str());
    x.title = l.substr(b + 1, c - b - 1);
    x.url = l.substr(c + 1);
    if (net::is_http_url(x.url.c_str()) && g_index.size() < INDEX_MAX) g_index.push_back(x);
  }
}

void save_index() {
  std::string o;
  char b[24];
  for (const Idx& x : g_index) {
    snprintf(b, sizeof b, "\t%lld\t", (long long)x.unix);
    o += x.hash;
    o += b;
    o += x.title;
    o += '\t';
    o += x.url;
    o += '\n';
  }
  sys::fsutil::write_atomic(kIndexPath, o.data(), o.size());
}

void drop_cached_page(const Idx& x) {
  char p[64];
  snprintf(p, sizeof p, "/cache/web/%s.txt", x.hash.c_str());
  purge_layout_cache(p);
  hal::fs::remove(p);
  snprintf(p, sizeof p, "/cache/web/%s.lnk", x.hash.c_str());
  hal::fs::remove(p);
}

// A page was fetched (or re-fetched): newest first, one entry per URL, oldest beyond INDEX_MAX evicted with its files.
void index_touch(const char* url, const char* title) {
  if (!g_index_loaded) load_index();
  char id[9];
  sys::fsutil::id8(url, 0, id);
  for (size_t i = 0; i < g_index.size(); i++)
    if (g_index[i].hash == id) {
      g_index.erase(g_index.begin() + (long)i);
      break;
    }
  Idx x;
  x.hash = id;
  x.title = clean_field(title);
  x.url = url;
  x.unix = hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0;
  g_index.insert(g_index.begin(), x);
  while (g_index.size() > INDEX_MAX) {
    drop_cached_page(g_index.back());
    g_index.pop_back();
  }
  save_index();
}

const Idx* index_find(const char* url) {
  if (!g_index_loaded) load_index();
  char id[9];
  sys::fsutil::id8(url, 0, id);
  for (const Idx& x : g_index)
    if (x.hash == id) return &x;
  return nullptr;
}

struct DefaultMark {
  const char *title, *url;
};
// ponytail: four text-friendly starters shown until the user saves a bookmark (then the file is the truth);
// upgrade path: ship them in a catalog the Dock updates.
const DefaultMark kDefaultMarks[] = {{"NPR text", "https://text.npr.org/"},
                                     {"Wikipedia", "https://en.wikipedia.org/wiki/Main_Page"},
                                     {"Hacker News", "https://news.ycombinator.com/"},
                                     {"CNN Lite", "https://lite.cnn.com/"}};

void load_marks() {
  g_marks.clear();
  g_marks_loaded = true;
  std::string raw;
  if (!sys::fsutil::read_file(kMarksPath, raw, 64 * budget::KiB)) {
    if (!hal::fs::exists(kMarksPath))
      for (const DefaultMark& d : kDefaultMarks) g_marks.push_back({d.url, d.title});
    return;
  }
  std::vector<std::string> lines;
  split_lines(raw, &lines);
  for (const std::string& l : lines) {
    const size_t t = l.find('\t');
    Mark m;
    m.url = t == std::string::npos ? l : l.substr(0, t);
    m.title = t == std::string::npos ? "" : l.substr(t + 1);
    if (m.title.empty()) m.title = short_url(m.url.c_str());
    if (net::is_http_url(m.url.c_str()) && g_marks.size() < MARKS_MAX) g_marks.push_back(m);
  }
}

void save_marks() {
  std::string o;
  for (const Mark& m : g_marks) o += m.url + "\t" + m.title + "\n";
  sys::fsutil::write_atomic(kMarksPath, o.data(), o.size());
}

int mark_index(const char* url) {
  if (!g_marks_loaded) load_marks();
  for (size_t i = 0; i < g_marks.size(); i++)
    if (g_marks[i].url == url) return (int)i;
  return -1;
}

// ---------------------------------------------------------------------------------------------- list screens

void build_home() {
  g_items.clear();
  if (!g_marks_loaded) load_marks();
  if (!g_index_loaded) load_index();
  Item a;
  a.label = "Search or enter address";
  a.sub = "Type a web address or search words";
  a.icon = "globe";
  a.two_line = true;
  a.act = kAddress;
  g_items.push_back(a);
  if (!g_marks.empty()) {
    Item s;
    s.section = true;
    s.label = "Bookmarks";
    g_items.push_back(s);
    for (size_t i = 0; i < g_marks.size(); i++) {
      Item m;
      m.label = g_marks[i].title;
      m.sub = short_url(g_marks[i].url.c_str());
      m.icon = "pin";
      m.two_line = true;
      m.act = kMark;
      m.arg = (int)i;
      g_items.push_back(m);
    }
  }
  if (!g_index.empty()) {
    Item s;
    s.section = true;
    s.label = "Recent pages";
    g_items.push_back(s);
    for (size_t i = 0; i < g_index.size() && i < RECENT_SHOWN; i++) {
      Item m;
      m.label = g_index[i].title.empty() ? short_url(g_index[i].url.c_str()) : g_index[i].title;
      m.sub = short_url(g_index[i].url.c_str());
      m.icon = "book";
      m.two_line = true;
      m.act = kRecent;
      m.arg = (int)i;
      g_items.push_back(m);
    }
  }
  if (g_sel >= (int)g_items.size() || g_items[(size_t)g_sel].section) g_sel = 0;
}

void build_links() {
  g_items.clear();
  Item a;
  a.icon = "pin";
  a.act = kAddMark;
  a.label = mark_index(g_url.c_str()) >= 0 ? "Remove bookmark" : "Bookmark this page";
  g_items.push_back(a);
  Item b;
  b.icon = "globe";
  b.act = kAddress;
  b.label = "Search or enter address";
  g_items.push_back(b);
  Item c;
  c.icon = "download";
  c.act = kReload;
  c.label = "Reload page";
  g_items.push_back(c);
  if (!g_links.empty()) {
    Item s;
    s.section = true;
    s.label = "Links on this page";
    g_items.push_back(s);
  }
  for (size_t i = 0; i < g_links.size(); i++) {
    Item l;
    char n[16];
    snprintf(n, sizeof n, "[%d] ", (int)i + 1);
    l.label = std::string(n) + short_url(g_links[i].c_str());
    l.act = kLink;
    l.arg = (int)i;
    g_items.push_back(l);
  }
}

int item_h(const Item& it) { return it.section ? sysui::SECTION_H : it.two_line ? sysui::ROW2_H : sysui::ROW1_H; }

void move_sel(int dir) {
  const int n = (int)g_items.size();
  if (n == 0) return;
  int i = g_sel;
  for (int k = 0; k < n; k++) {
    i = (i + dir + n) % n;
    if (!g_items[(size_t)i].section) break;
  }
  g_sel = i;
}

void draw_list(const char* title, const char* ok) {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  const ui::chrome::Rect cr = ui::chrome::Painter::content_rect();
  // Scroll the minimum that keeps the selected row inside the content rect.
  int y = 0, sel_top = 0, sel_bot = 0;
  for (size_t i = 0; i < g_items.size(); i++) {
    if ((int)i == g_sel) {
      sel_top = y;
      sel_bot = y + item_h(g_items[i]);
    }
    y += item_h(g_items[i]);
  }
  if (sel_bot - g_scroll > cr.h) g_scroll = sel_bot - cr.h;
  if (sel_top - g_scroll < 0) g_scroll = sel_top;
  y = cr.y - g_scroll;
  for (size_t i = 0; i < g_items.size(); i++) {
    const Item& it = g_items[i];
    const int h = item_h(it);
    if (y + h > cr.y && y < cr.y + cr.h) {
      if (it.section) {
        sysui::draw_section(p, y, it.label.c_str());
      } else {
        sysui::Row r;
        r.icon = it.icon;
        r.label = it.label.c_str();
        r.sub = it.sub.c_str();
        r.two_line = it.two_line;
        r.selected = (int)i == g_sel;
        r.rule = true;
        sysui::draw_row(p, y, r);
      }
    }
    y += h;
  }
  sysui::top_bar(p, title);  // bars last: they cover rows scrolled under them
  sysui::hint_bar(p, "back", ok, "up", "down");
}

// ---------------------------------------------------------------------------------------------- messages

void paint_message(const char* line, const char* sub) {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Browser");
  const ui::chrome::Rect cr = ui::chrome::Painter::content_rect();
  using ui::chrome::Font;
  sysui::draw_note(p, cr, nullptr, line, sub);
  sysui::hint_bar(p, "", "", "", "");
}

// Blocking work is about to start (plan 2.4): put a frame on the panel first.
void show_message(const char* line, const char* sub) {
  paint_message(line, sub);
  shell::policy().on_key();
  shell::policy().show(hal::display::Mode::Fast);
}

void layout_hook(void*) { show_message("Working...", "Laying out the page"); }

void set_error(const char* text) {
  snprintf(g_err, sizeof g_err, "%s", text);
  g_mode = Mode::Error;
  shell::mark_dirty();
}

// ---------------------------------------------------------------------------------------------- fetching

enum class Fetch : uint8_t { Ok, Offline, Failed };  // Offline: the cache may stand in; Failed: show the error

struct FetchCtx {
  text::Html2Text* conv = nullptr;
  hal::fs::File* f = nullptr;
  bool write_fail = false;
  size_t bytes = 0;
  uint32_t calls = 0;
};
bool out_sink(void* c, const char* p, size_t n) {
  FetchCtx* x = (FetchCtx*)c;
  if (hal::fs::write(x->f, p, n) != n) {
    x->write_fail = true;
    return false;
  }
  x->bytes += n;
  return true;
}
bool net_sink(void* c, const uint8_t* p, size_t n) {
  FetchCtx* x = (FetchCtx*)c;
  if ((++x->calls & 15) == 0) sys::watchdog::feed();
  return x->conv->feed(p, n);
}

struct WifiHold {
  bool held = false;
  ~WifiHold() {
    if (held) sys::radio::wifi_release();
  }
};

Fetch fetch(const char* url, char* why, size_t why_cap) {
  why[0] = 0;
  WifiHold hold;
  const sys::radio::Status rs = sys::radio::wifi_acquire();
  if (rs != sys::radio::Status::Ok) {
    snprintf(why, why_cap, "%s", sys::radio::message(rs));
    return Fetch::Offline;
  }
  hold.held = true;
  if (!hal::net::joined() && !apps::wifi::autojoin()) {
    snprintf(why, why_cap, "Not connected to Wi-Fi");
    return Fetch::Offline;
  }
  char txt[64], part[72], lnk[64];
  cache_path(url, ".txt", txt, sizeof txt);
  cache_path(url, ".lnk", lnk, sizeof lnk);
  snprintf(part, sizeof part, "%s.part", txt);
  if (!ensure_dir("/cache/web")) {
    snprintf(why, why_cap, "Card write failed");
    return Fetch::Failed;
  }
  FetchCtx fc;
  fc.f = hal::fs::open(part, "w");
  if (!fc.f) {
    snprintf(why, why_cap, "Card write failed");
    return Fetch::Failed;
  }
  text::Html2Text conv(url, out_sink, &fc);
  fc.conv = &conv;
  hal::net::Req r{};
  r.method = "GET";
  r.url = url;
  r.hdr[0] = "User-Agent: Shipwright";
  r.hdr[1] = "Accept: text/html,text/plain;q=0.9,*/*;q=0.1";
  const int st = hal::net::http(r, net_sink, &fc, FETCH_MAX_BYTES);
  // The cap stops the transfer on purpose: what was read is the page.
  const bool ok = (st >= 200 && st < 300) || (conv.truncated() && !fc.write_fail);
  conv.finish();
  if (fc.write_fail) {
    hal::fs::close(fc.f);
    hal::fs::remove(part);
    snprintf(why, why_cap, "Card write failed");
    return Fetch::Failed;
  }
  if (!ok) {
    hal::fs::close(fc.f);
    hal::fs::remove(part);
    if (st < 0) {
      // Say which step failed (codes from hal::net::http); details go to /log.txt.
      const char* w = st == -2   ? "Could not connect (DNS or TLS)"
                      : st == -3 ? "Page too large"
                      : st == -6 ? "Read timed out"
                      : st == -7 ? "Redirect refused"
                      : st == -5 ? "Network busy, try again"
                                 : "Network error";
      snprintf(why, why_cap, "%s", w);
      return Fetch::Offline;
    }
    snprintf(why, why_cap, "HTTP %d", st);
    return st >= 500 ? Fetch::Offline : Fetch::Failed;
  }
  if (fc.bytes == 0) {
    static const char kEmpty[] = "(This page has no text.)\n";
    hal::fs::write(fc.f, kEmpty, sizeof kEmpty - 1);
  }
  hal::fs::close(fc.f);
  hal::fs::remove(txt);
  if (!hal::fs::rename(part, txt)) {
    hal::fs::remove(part);
    snprintf(why, why_cap, "Card write failed");
    return Fetch::Failed;
  }
  purge_layout_cache(txt);
  const std::string links = conv.links_text();
  if (links.empty()) hal::fs::remove(lnk);
  else sys::fsutil::write_atomic(lnk, links.data(), links.size());
  char host[64];
  host_of(url, host, sizeof host);
  index_touch(url, conv.title().empty() ? host : conv.title().c_str());
  sys::fsutil::jsonl_append(kHistoryPath, url);
  sys::fsutil::jsonl_trim(kHistoryPath, HISTORY_LINES);
  return Fetch::Ok;
}

void load_links(const char* url) {
  g_links.clear();
  char lnk[64];
  cache_path(url, ".lnk", lnk, sizeof lnk);
  std::string raw;
  if (sys::fsutil::read_file(lnk, raw, 256 * budget::KiB)) split_lines(raw, &g_links);
  if (g_links.size() > (size_t)text::Html2Text::MAX_LINKS) g_links.resize((size_t)text::Html2Text::MAX_LINKS);
}

bool relocate() {
  const Err e = g_s.locate(g_cur, &g_pp);
  if (e != Err::Ok) {
    set_error(::reader::err_text(e));
    return false;
  }
  return true;
}

// Loads `url` into the session: fresh from the network when `prefer_net` (or nothing is cached), else from the cache.
// A network failure falls back to the cache ("cached" on the status line). Leaves Mode::Page or Mode::Error.
bool load_page(const char* url_in, bool prefer_net) {
  const std::string url = url_in;
  g_cached = false;
  if (!hal::fs::mounted()) {
    g_url = url;
    set_error("Insert card");
    return false;
  }
  char host[64];
  host_of(url.c_str(), host, sizeof host);
  show_message("Loading...", url.c_str());
  char txt[64];
  cache_path(url.c_str(), ".txt", txt, sizeof txt);
  bool have = hal::fs::exists(txt);
  char why[48] = "";
  bool from_cache = have;
  if (prefer_net || !have) {
    const Fetch f = fetch(url.c_str(), why, sizeof why);
    if (f == Fetch::Ok) {
      have = true;
      from_cache = false;
    } else if (!(f == Fetch::Offline && have)) {
      g_url = url;
      set_error(why[0] ? why : "Cannot load page");
      return false;
    }
  }
  g_s.close();
  g_s.set_build_hook(layout_hook, nullptr);
  g_s.set_bottom_margin(from_cache ? ui::chrome::STATUS_LINE_H : 0);  // the layout reserves the "cached" line
  const Err e = g_s.open(txt);
  if (e != Err::Ok) {
    g_url = url;
    set_error(::reader::err_text(e));
    return false;
  }
  g_url = url;
  g_cached = from_cache;
  const Idx* ix = index_find(url.c_str());
  g_cached_at = ix ? ix->unix : 0;
  g_title = ix && !ix->title.empty() ? ix->title : std::string(host);
  load_links(url.c_str());
  g_cur = Position();
  g_mode = Mode::Page;
  if (!relocate()) return false;
  shell::mark_dirty();
  return true;
}

void push_hist() {
  if (g_url.empty()) return;
  if (g_hist_n == HIST_MAX) {
    for (int i = 1; i < HIST_MAX; i++) g_hist[i - 1] = g_hist[i];
    g_hist_n--;
  }
  g_hist[g_hist_n].url = g_url;
  g_hist[g_hist_n].ch = g_cur.ch;
  g_hist_n++;
}

void go_home() {
  g_s.close();
  g_hist_n = 0;
  g_links.clear();
  g_mode = Mode::Home;
  g_sel = g_scroll = 0;
  g_cached = false;
  build_home();
  shell::mark_dirty();
}

// Back: the previous page from the history (from the cache, at its old position), else Home.
void go_back() {
  if (g_hist_n == 0) {
    go_home();
    return;
  }
  const Hist h = g_hist[--g_hist_n];
  if (load_page(h.url.c_str(), false) && g_mode == Mode::Page) {
    g_cur.ch = h.ch;
    relocate();
  }
}

void follow(const char* url) {
  push_hist();
  load_page(url, true);
}

// A page typed or picked from Home starts a fresh trail.
void start_page(const char* url, bool prefer_net) {
  g_hist_n = 0;
  load_page(url, prefer_net);
}

void open_entry(Mode from) {
  g_entry_from = from;
  g_kb_ref().open("Search or enter address", "", 120, true);
  g_mode = Mode::Entry;
  shell::mark_dirty();
}

void submit_entry(const char* text_in) {
  char url[net::kMaxUrl];
  if (!url_from_input(text_in, url, sizeof url)) {
    set_error("Only http and https addresses work");
    return;
  }
  if (g_entry_from == Mode::Home) start_page(url, true);
  else follow(url);
}

void turn(bool forward) {
  PagePos np = g_pp;
  if (!(forward ? g_s.next(&np) : g_s.prev(&np))) return;
  g_pp = np;
  Position p;
  if (g_s.position_of(g_pp, &p) == Err::Ok) g_cur = p;
  shell::mark_dirty();
}

bool is_up_down(input::Key k) {
  return k == input::Key::Prev || k == input::Key::Left || k == input::Key::Next || k == input::Key::Right;
}
int dir_of(input::Key k) { return k == input::Key::Prev || k == input::Key::Left ? -1 : 1; }

void activate(bool held) {
  if (g_sel < 0 || g_sel >= (int)g_items.size()) return;
  const Item it = g_items[(size_t)g_sel];
  switch (it.act) {
    case kAddress: open_entry(g_mode); return;
    case kMark:
      if (held) {  // hold Ok deletes the bookmark
        if (it.arg < (int)g_marks.size()) {
          g_marks.erase(g_marks.begin() + it.arg);
          save_marks();
        }
        build_home();
        shell::mark_dirty();
      } else if (it.arg < (int)g_marks.size()) {
        const std::string u = g_marks[(size_t)it.arg].url;
        start_page(u.c_str(), true);
      }
      return;
    case kRecent:
      if (!held && it.arg < (int)g_index.size()) {
        const std::string u = g_index[(size_t)it.arg].url;
        start_page(u.c_str(), false);  // recent pages open from the cache, no network needed
      }
      return;
    case kAddMark: {
      if (held) return;
      const int i = mark_index(g_url.c_str());
      if (i >= 0) {
        g_marks.erase(g_marks.begin() + i);
      } else if (g_marks.size() < MARKS_MAX) {
        g_marks.push_back({g_url, g_title});
      }
      save_marks();
      build_links();
      shell::mark_dirty();
      return;
    }
    case kReload:
      if (!held) load_page(g_url.c_str(), true);
      return;
    case kLink:
      if (!held && it.arg < (int)g_links.size()) {
        const std::string u = g_links[(size_t)it.arg];
        follow(u.c_str());
      }
      return;
  }
}

// ---------------------------------------------------------------------------------------------- screen

void draw_page() {
  freeink::book::Page pg;
  const Err e = g_s.page(g_pp, &pg);
  if (e != Err::Ok) {
    set_error(::reader::err_text(e));
    return;
  }
  uint8_t* fb = hal::display::fb();
  ::reader::Source src;  // text only: no images, no ZIP
  ::reader::render(fb, pg, g_s.fonts(), src, nullptr);
  ui::chrome::Painter pt(fb);
  ui::chrome::TopBar tb;
  book_reader::fill_top_bar(&tb);
  tb.title = g_title.c_str();
  pt.top_bar(tb);
  const char* labels[ui::chrome::HINT_SLOTS] = {"back", "links", "prev", "next"};  // slot order: Back, Ok, Left, Right
  pt.hint_bar(labels);
  // ponytail: a cached page is paginated under its own layout generation (the status line height is part of the
  // bottom margin), so the same page cached and fresh costs two layout caches; upgrade path: none needed.
  if (g_cached) {
    char age[32], line[64];
    timeutil::format_age(hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0, g_cached_at, age, sizeof age);
    if (g_cached_at > 0 && hal::clock::rtc_ok()) snprintf(line, sizeof line, "cached, updated %s", age);
    else snprintf(line, sizeof line, "cached");
    pt.status_line(line);
  }
}

void draw_error() {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Browser");
  const ui::chrome::Rect cr = ui::chrome::Painter::content_rect();
  using ui::chrome::Font;
  sysui::draw_note(p, cr, nullptr, g_err[0] ? g_err : "Cannot load page", g_url.empty() ? nullptr : g_url.c_str());
  sysui::hint_bar(p, "back", "", "", "");
}

void enter() {
  g_s.close();
  g_err[0] = 0;
  g_hist_n = 0;
  g_links.clear();
  g_marks_loaded = g_index_loaded = false;  // the card may have changed since the last visit
  g_cached = false;
  g_sel = g_scroll = 0;
  g_mode = Mode::Home;
  build_home();
  shell::mark_dirty();
  if (g_pending[0]) {
    char url[net::kMaxUrl];
    snprintf(url, sizeof url, "%s", g_pending);
    g_pending[0] = 0;
    start_page(url, true);
  }
}

void leave() {
  g_s.close();
  g_links.clear();
  g_items.clear();
}

void key(input::Key k, bool held) {
  switch (g_mode) {
    case Mode::Home:
      if (k == input::Key::Back) {
        if (!held) shell::pop();
      } else if (k == input::Key::Ok) {
        activate(held);
      } else if (!held && is_up_down(k)) {
        move_sel(dir_of(k));
        shell::mark_dirty();
      }
      return;
    case Mode::Page:
      if (k == input::Key::Ok) {
        if (held) {
          open_entry(Mode::Page);
        } else {
          g_sel = 0;
          g_scroll = 0;
          build_links();
          g_mode = Mode::Links;
          shell::mark_dirty();
        }
      } else if (held) {
        return;
      } else if (k == input::Key::Next || k == input::Key::Right) {
        turn(true);
      } else if (k == input::Key::Prev || k == input::Key::Left) {
        turn(false);
      } else if (k == input::Key::Back) {
        go_back();
      }
      return;
    case Mode::Links:
      if (k == input::Key::Back) {
        if (!held) {
          g_mode = Mode::Page;
          shell::mark_dirty();
        }
      } else if (k == input::Key::Ok) {
        activate(held);
      } else if (!held && is_up_down(k)) {
        move_sel(dir_of(k));
        shell::mark_dirty();
      }
      return;
    case Mode::Entry: {
      const ui::Keyboard::Result r = g_kb_ref().key(k, held);
      if (r == ui::Keyboard::Result::Cancel) {
        g_mode = g_entry_from;
        if (g_mode == Mode::Page && !g_s.is_open()) g_mode = Mode::Home;
        shell::mark_dirty();
      } else if (r == ui::Keyboard::Result::Submit) {
        char text[ui::Keyboard::TEXT_CAP];
        snprintf(text, sizeof text, "%s", g_kb_ref().text());
        submit_entry(text);
      } else if (r != ui::Keyboard::Result::None) {
        shell::mark_dirty();
      }
      return;
    }
    case Mode::Error:
      if (k == input::Key::Back && !held) go_back();
      return;
  }
}

void tick() { sys::radio::tick(); }

void draw() {
  switch (g_mode) {
    case Mode::Home: draw_list("Browser", "open"); break;
    case Mode::Links: draw_list("Links", "open"); break;
    case Mode::Page: draw_page(); if (g_mode == Mode::Error) draw_error(); break;
    case Mode::Entry: {
      ui::Canvas c(hal::display::fb());
      g_kb_ref().draw(c, ui::chrome::TOP_H, false);
      ui::chrome::Painter p(hal::display::fb());
      sysui::top_bar(p, "Browser");
      sysui::hint_bar(p, "cancel", "type", "", "");
      break;
    }
    case Mode::Error: draw_error(); break;
  }
}

}  // namespace

const ui::Screen browser_screen = {enter, key, tick, draw, leave};

bool open() {
  g_pending[0] = 0;
  if (!shell::stack().push(&browser_screen)) return false;
  shell::mark_dirty();
  return true;
}

bool open_url(const char* url) {
  if (!url || !net::is_http_url(url) || strlen(url) >= sizeof g_pending) return false;
  snprintf(g_pending, sizeof g_pending, "%s", url);
  if (!shell::stack().push(&browser_screen)) {
    g_pending[0] = 0;
    return false;
  }
  shell::mark_dirty();
  return true;
}

void test_submit_address(const char* text) {
  submit_entry(text);  // g_entry_from was set by open_entry()
}

void reset() {
  g_s.close();
  g_mode = Mode::Home;
  g_hist_n = 0;
  g_url.clear();
  g_title.clear();
  g_err[0] = g_pending[0] = 0;
  g_cached = false;
  g_cur = Position();
  g_pp = PagePos();
  g_links.clear();
  g_index.clear();
  g_index_loaded = false;
  g_marks.clear();
  g_marks_loaded = false;
  g_items.clear();
  g_sel = g_scroll = 0;
}

Mode mode() { return g_mode; }
const char* url() { return g_url.c_str(); }
const char* page_title() { return g_title.c_str(); }
bool cached() { return g_cached; }
const char* error_text() { return g_err; }
int link_count() { return (int)g_links.size(); }
const char* link_url(int i) { return i >= 0 && i < (int)g_links.size() ? g_links[(size_t)i].c_str() : ""; }
int history_depth() { return g_hist_n; }
int list_count() { return (int)g_items.size(); }
int list_selected() { return g_sel; }
Session& session() { return g_s; }
PagePos page_at() { return g_pp; }

}  // namespace browser
}  // namespace apps
