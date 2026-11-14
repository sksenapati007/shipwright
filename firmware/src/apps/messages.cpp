#include "apps/messages.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "apps/settings.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/widgets.h"

namespace apps {
namespace messages {
namespace {

namespace nt = net::ntfy;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

enum class Job : uint8_t { None, Sync, Choice, Text };

constexpr int kBoxW = 360;     // widest bubble
constexpr int kPad = 10;
constexpr int kGap = 16;       // below a bubble
constexpr int kMaxLines = 24;  // a 320-byte body at 28 columns needs 12
constexpr int kScrollStep = 150;

Phase g_phase = Phase::Threads;
int16_t g_tidx[kMaxThreads];   // thread -> index (nt::at) of its newest page
int g_nthr = 0;
int g_sel = 0, g_top = 0;
char g_key[kKeyCap] = "";      // thread open in the Thread / Quick / Reply phases
char g_open[kKeyCap] = "";     // thread to open on the next enter()
char g_msg[72] = "";
int g_scroll = 0, g_max_scroll = 0;
int g_qsel = 0;                // quick-reply row
Job g_job = Job::None;
int g_job_choice = 0;
bool g_busy_drawn = false;
int64_t g_updated = 0;

ui::Keyboard& kb() { return ui::shared_keyboard(); }
int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void say(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }

bool same_thread(const nt::Page& p, const char* key) {
  char k[kKeyCap];
  thread_key(p, k, sizeof k);
  return strcmp(k, key) == 0;
}

void rebuild() {
  g_nthr = 0;
  for (int i = 0; i < nt::count() && g_nthr < kMaxThreads; i++) {
    const nt::Page* p = nt::at(i);
    char k[kKeyCap];
    thread_key(*p, k, sizeof k);
    bool seen = false;
    for (int j = 0; j < g_nthr && !seen; j++) seen = same_thread(*nt::at(g_tidx[j]), k);
    if (!seen) g_tidx[g_nthr++] = (int16_t)i;
  }
  if (g_sel >= g_nthr) g_sel = g_nthr - 1;
  if (g_sel < 0) g_sel = 0;
}

int unread_in(const char* key) {
  int n = 0;
  for (int i = 0; i < nt::count(); i++) {
    const nt::Page* p = nt::at(i);
    if (!p->read && same_thread(*p, key)) n++;
  }
  return n;
}
int pending_in(const char* key) {
  int n = 0;
  for (int i = 0; i < nt::count(); i++) {
    const nt::Page* p = nt::at(i);
    if (p->pending && same_thread(*p, key)) n++;
  }
  return n;
}

// The page a reply goes to: the newest page of the open thread, when it is still unanswered.
const nt::Page* reply_target() {
  for (int i = 0; i < nt::count(); i++) {
    const nt::Page* p = nt::at(i);
    if (same_thread(*p, g_key)) return p->answered ? nullptr : p;
  }
  return nullptr;
}
bool has_real_choices(const nt::Page& p) { return p.n_choices > 1 || strcmp(p.choice[0], "OK") != 0; }
int quick_rows(const nt::Page& p) { return p.n_choices + 1; }  // the choices, then "Type a reply..."

bool radio_up(char* why, size_t cap) {
  const sys::radio::Status s = sys::radio::wifi_acquire();
  if (s != sys::radio::Status::Ok) {
    snprintf(why, cap, "%s", sys::radio::message(s));
    return false;
  }
  if (!hal::net::joined() && !apps::wifi::autojoin(10000)) {
    sys::radio::wifi_release();
    snprintf(why, cap, "Not connected to Wi-Fi");
    return false;
  }
  return true;
}

void open_thread_now(const char* key) {
  snprintf(g_key, sizeof g_key, "%s", key);
  for (int i = 0; i < nt::count(); i++) {
    const nt::Page* p = nt::at(i);
    if (!p->read && same_thread(*p, g_key)) nt::mark_read(p->id);
  }
  g_scroll = INT_MAX;  // the newest bubble
  g_max_scroll = 0;
  g_phase = Phase::Thread;
}

void enter() {
  g_phase = Phase::Threads;
  g_msg[0] = 0;
  g_job = Job::None;
  nt::reset();  // the card may have changed (USB drive, Harbor)
  nt::load();
  rebuild();
  if (g_open[0]) {
    char key[kKeyCap];
    snprintf(key, sizeof key, "%s", g_open);
    g_open[0] = 0;
    for (int k = 0; k < g_nthr; k++) {
      char tk[kKeyCap];
      thread_key(*nt::at(g_tidx[k]), tk, sizeof tk);
      if (!strcmp(tk, key)) {
        g_sel = k;
        open_thread_now(key);
        break;
      }
    }
  }
  shell::mark_dirty();
}
void leave() { g_job = Job::None; }

void run_sync() {
  char m[72];
  sync_pages(m, sizeof m);
  say(m);
  rebuild();
  g_scroll = INT_MAX;
}

void run_answer(int choice, const char* text) {
  const nt::Page* t = reply_target();
  if (!t) {
    say("Nothing to answer");
    g_phase = Phase::Thread;
    return;
  }
  if (!hal::fs::mounted()) {
    say("Insert a card to answer");
    g_phase = Phase::Thread;
    return;
  }
  char id[nt::kIdCap];
  snprintf(id, sizeof id, "%s", t->id);
  char why[64];
  // Answer first, so the answer is stored whatever the network does; reply() delivers when the link is up.
  const bool up = radio_up(why, sizeof why);
  const nt::Err e = nt::reply(id, choice, text);
  if (up) sys::radio::wifi_release();
  if (e == nt::Err::Ok) say("Sent");
  else if (e == nt::Err::Offline || e == nt::Err::Http) say("Saved. Will send when online");
  else say(nt::message(e));
  rebuild();
  g_scroll = INT_MAX;
  g_phase = Phase::Thread;
}

void tick() {
  if (g_job == Job::None || !g_busy_drawn) return;  // the busy frame must be on screen first
  const Job j = g_job;
  g_job = Job::None;
  if (j == Job::Sync) run_sync();
  else if (j == Job::Choice) run_answer(g_job_choice, nullptr);
  else run_answer(-1, kb().text());
  shell::mark_dirty();
}

void start(Job j, int choice = 0) {
  g_job = j;
  g_job_choice = choice;
  g_busy_drawn = false;
  g_msg[0] = 0;
}

void key_threads(input::Key k, bool held) {
  if (held) return;
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Left: start(Job::Sync); break;
    case input::Key::Prev: if (g_nthr) g_sel = g_sel == 0 ? g_nthr - 1 : g_sel - 1; break;
    case input::Key::Next:
    case input::Key::Right: if (g_nthr) g_sel = g_sel + 1 >= g_nthr ? 0 : g_sel + 1; break;
    case input::Key::Ok:
      if (g_nthr) {
        char key[kKeyCap];
        thread_key(*nt::at(g_tidx[g_sel]), key, sizeof key);
        open_thread_now(key);
      }
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_thread(input::Key k, bool held) {
  if (held) return;
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back:
      g_phase = Phase::Threads;
      rebuild();
      break;
    case input::Key::Left: start(Job::Sync); break;
    case input::Key::Prev: g_scroll = (g_scroll < g_max_scroll ? g_scroll : g_max_scroll) - kScrollStep; if (g_scroll < 0) g_scroll = 0; break;
    case input::Key::Next:
    case input::Key::Right:
      g_scroll += kScrollStep;
      if (g_scroll > g_max_scroll) g_scroll = g_max_scroll;
      break;
    case input::Key::Ok: {
      const nt::Page* t = reply_target();
      if (!t) {
        say("Waiting for the agent to write");
      } else if (has_real_choices(*t)) {
        g_qsel = 0;
        g_phase = Phase::Quick;
      } else {
        kb() = ui::Keyboard();
        kb().open("Your reply", "", nt::kAnswerCap - 1, true);
        g_phase = Phase::Reply;
      }
      break;
    }
    default: return;
  }
  shell::mark_dirty();
}

void key_quick(input::Key k, bool held) {
  if (held) return;
  const nt::Page* t = reply_target();
  if (!t) {
    g_phase = Phase::Thread;
    shell::mark_dirty();
    return;
  }
  const int rows = quick_rows(*t);
  switch (k) {
    case input::Key::Back: g_phase = Phase::Thread; break;
    case input::Key::Prev:
    case input::Key::Left: g_qsel = g_qsel == 0 ? rows - 1 : g_qsel - 1; break;
    case input::Key::Next:
    case input::Key::Right: g_qsel = g_qsel + 1 >= rows ? 0 : g_qsel + 1; break;
    case input::Key::Ok:
      if (g_qsel < t->n_choices) {
        start(Job::Choice, g_qsel);
      } else {
        kb() = ui::Keyboard();
        kb().open("Your reply", "", nt::kAnswerCap - 1, true);
        g_phase = Phase::Reply;
      }
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_reply(input::Key k, bool held) {
  const ui::Keyboard::Result r = kb().key(k, held);
  if (r == ui::Keyboard::Result::Cancel) {
    g_phase = Phase::Thread;
  } else if (r == ui::Keyboard::Result::Submit) {
    if (!kb().text()[0]) say("Type something first");
    else start(Job::Text);
  } else if (r == ui::Keyboard::Result::Changed) {
    g_msg[0] = 0;
  }
  shell::mark_dirty();
}

void key(input::Key k, bool held) {
  if (g_job != Job::None) return;  // busy
  switch (g_phase) {
    case Phase::Threads: key_threads(k, held); return;
    case Phase::Thread: key_thread(k, held); return;
    case Phase::Quick: key_quick(k, held); return;
    case Phase::Reply: key_reply(k, held); return;
  }
}

// ---- drawing ----
struct Seg {
  uint16_t off, len;
};

int width_of(Painter& pt, Font f, const char* s, size_t n) {
  char buf[160];
  if (n >= sizeof buf) return 100000;
  memcpy(buf, s, n);
  buf[n] = 0;
  return pt.text_width(buf, f);
}

// Greedy word wrap into at most `max` lines of `maxw` pixels. '\n' breaks a line; a word wider than a line is cut.
int wrap(Painter& pt, Font f, int maxw, const char* text, Seg* out, int max) {
  const size_t len = strlen(text);
  size_t i = 0;
  int n = 0;
  while (i < len && n < max) {
    const size_t start = i;
    size_t fit_end = start, next = len + 1;
    size_t pos = start;
    for (;;) {
      size_t k = pos;
      while (k < len && text[k] != ' ' && text[k] != '\n') k++;
      if (width_of(pt, f, text + start, k - start) <= maxw) {
        fit_end = k;
        if (k >= len || text[k] == '\n') {
          next = k + 1;
          break;
        }
        pos = k + 1;
        continue;
      }
      if (fit_end == start) {  // one word wider than the line: cut it by characters
        size_t m = 1;
        while (start + m < k && width_of(pt, f, text + start, m + 1) <= maxw) m++;
        while (m > 1 && ((unsigned char)text[start + m] & 0xC0) == 0x80) m--;  // not inside a UTF-8 sequence
        fit_end = start + m;
        next = fit_end;
      } else {
        next = fit_end + 1;  // skip the space
      }
      break;
    }
    out[n].off = (uint16_t)start;
    out[n].len = (uint16_t)(fit_end - start);
    n++;
    i = next;
  }
  return n;
}

// Rounded rectangle, radius 8 (per-row insets of a quarter circle).
void rrect(gfx::Target& t, int x, int y, int w, int h, gfx::Ink ink) {
  static const uint8_t kInset[8] = {5, 3, 2, 1, 1, 0, 0, 0};
  for (int r = 0; r < h; r++) {
    int in = 0;
    if (r < 8) in = kInset[r];
    else if (h - 1 - r < 8) in = kInset[h - 1 - r];
    if (w - 2 * in > 0) t.fill(x + in, y + r, w - 2 * in, 1, ink);
  }
}

// One bubble with its header above; returns the height it takes (header, box and the gap). Draws only when `draw`
// and it touches [clip_top, clip_bot).
int bubble(Painter& pt, int y, bool draw, bool sent, const char* text, const char* hdr, int clip_top, int clip_bot) {
  const Font bf = Font::Body;
  const int lh = pt.line_h(bf);
  Seg segs[kMaxLines];
  const int n = wrap(pt, bf, kBoxW - 2 * kPad, text, segs, kMaxLines);
  int tw = 0;
  for (int i = 0; i < n; i++) {
    const int w = width_of(pt, bf, text + segs[i].off, segs[i].len);
    if (w > tw) tw = w;
  }
  const int bw = (tw + 2 * kPad < 56) ? 56 : tw + 2 * kPad;
  const int bh = (n ? n : 1) * lh + 2 * kPad;
  const int hh = pt.line_h(Font::Small) + 4;
  const int total = hh + bh + kGap;
  if (draw && y + total > clip_top && y < clip_bot) {
    if (sent) pt.text_right(L::RIGHT_X, y, hdr, Font::Small);
    else pt.text(L::MARGIN, y, hdr, Font::Small);
    const int bx = sent ? L::RIGHT_X - bw : L::MARGIN;
    const int by = y + hh;
    rrect(pt.target(), bx, by, bw, bh, gfx::Ink::Black);
    if (!sent) rrect(pt.target(), bx + 2, by + 2, bw - 4, bh - 4, gfx::Ink::White);
    for (int i = 0; i < n; i++) {
      char buf[160];
      const size_t m = segs[i].len < sizeof buf - 1 ? segs[i].len : sizeof buf - 1;
      memcpy(buf, text + segs[i].off, m);
      buf[m] = 0;
      pt.text(bx + kPad, by + kPad + i * lh, buf, bf, sent ? gfx::Ink::White : gfx::Ink::Black);
    }
  }
  return total;
}

// Walks the open thread oldest first. Returns the content height; draws (shifted up by `off`) when `draw`.
int thread_pass(Painter& pt, bool draw, int top, int bot, int off) {
  const timeutil::Tz tz = shell::load_tz();
  const bool h24 = sys::settings::get_bool("clock.24h");
  const int64_t now = now_s();
  int y = top + 8 - off;
  for (int i = nt::count() - 1; i >= 0; i--) {
    const nt::Page* p = nt::at(i);
    if (!same_thread(*p, g_key)) continue;
    char stamp[40], hdr[80];
    format_stamp(now, p->time, tz, h24, stamp, sizeof stamp);
    snprintf(hdr, sizeof hdr, stamp[0] ? "%s  %s" : "%s", sender(*p), stamp);
    y += bubble(pt, y, draw, false, p->body[0] ? p->body : p->title, hdr, top, bot);
    if (p->answered) y += bubble(pt, y, draw, true, p->answer, p->pending ? "You  waiting to send" : "You", top, bot);
  }
  return y + off - top;
}

void status(Painter& pt) {
  char st[96];
  if (g_msg[0]) {
    snprintf(st, sizeof st, "%s", g_msg);
  } else if (g_updated > 0) {
    char age[32];
    timeutil::format_age(now_s(), g_updated, age, sizeof age);
    snprintf(st, sizeof st, "MESSAGES  updated %s", age);
  } else {
    snprintf(st, sizeof st, "MESSAGES  not updated yet");
  }
  pt.status_line(st);
}

void draw_threads(Painter& pt) {
  sysui::top_bar(pt, "Messages");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int per = r.h / sysui::ROW2_H;
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + per) g_top = g_sel - per + 1;
  int y = r.y;
  for (int k = g_top; k < g_nthr && k < g_top + per; k++) {
    const nt::Page* p = nt::at(g_tidx[k]);
    char key[kKeyCap], title[96], sub[160], line[nt::kBodyCap + 48], age[32], body[nt::kBodyCap];
    thread_key(*p, key, sizeof key);
    pt.fit(key, Font::BodyBold, L::RIGHT_X - L::TEXT_X - 70, title, sizeof title);
    const char* src = p->answered ? p->answer : (p->body[0] ? p->body : p->title);
    size_t j = 0;
    for (size_t i = 0; src[i] && j < sizeof body - 1; i++) body[j++] = (unsigned char)src[i] < 0x20 ? ' ' : src[i];
    body[j] = 0;
    timeutil::format_age(now_s(), p->time, age, sizeof age);
    snprintf(line, sizeof line, "%s%s \xC2\xB7 %s", p->answered ? "You: " : "", age, body);
    pt.fit(line, Font::Small, L::RIGHT_X - L::TEXT_X - 70, sub, sizeof sub);
    sysui::Row row;
    row.selected = k == g_sel;
    row.rule = true;
    row.icon = "chat";
    row.label = title;
    row.sub = sub;
    row.two_line = true;
    row.chevron = false;
    row.trail = unread_in(key) > 0 ? "new" : pending_in(key) > 0 ? "queued" : nullptr;
    y += sysui::draw_row(pt, y, row);
  }
  if (g_nthr == 0) {
    const char* t = !hal::fs::mounted() ? "Messages are kept on the SD card. Insert one first."
                    : !nt::configured() ? "Messages need Pages. Open Harbor and choose Set up Pages."
                                        : "No messages yet. Choose refresh.";
    sysui::draw_para(pt, L::MARGIN, y + 20, L::CONTENT_W, t);
  }
  status(pt);
  sysui::hint_bar(pt, "back", g_nthr ? "open" : "", "refresh", "");
}

void draw_thread(Painter& pt) {
  const ui::chrome::Rect r = Painter::content_rect(true);
  pt.target().clear();
  const int total = thread_pass(pt, false, r.y, r.y + r.h, 0);
  g_max_scroll = total > r.h ? total - r.h : 0;
  if (g_scroll > g_max_scroll) g_scroll = g_max_scroll;
  thread_pass(pt, true, r.y, r.y + r.h, g_scroll);
  char title[96];
  pt.fit(g_key, Font::BodyBold, 300, title, sizeof title);
  sysui::top_bar(pt, title);  // the bars are drawn last: bubbles scrolled under them are covered
  status(pt);
  const nt::Page* t = reply_target();
  sysui::hint_bar(pt, "back", t ? "reply" : "", "refresh", "");
}

void draw_quick(Painter& pt) {
  sysui::top_bar(pt, "Reply");
  const nt::Page* t = reply_target();
  if (!t) return;
  const ui::chrome::Rect r = Painter::content_rect(true);
  int y = r.y + 12;
  char buf[96];
  pt.fit(g_key, Font::LargeBold, L::CONTENT_W, buf, sizeof buf);
  pt.text(L::MARGIN, y, buf, Font::LargeBold);
  y += pt.line_h(Font::LargeBold) + 8;
  if (t->body[0]) y = sysui::draw_para(pt, L::MARGIN, y, L::CONTENT_W, t->body) + 8;
  y += sysui::draw_section(pt, y, "Reply");
  for (int i = 0; i < quick_rows(*t); i++) {
    sysui::Row row;
    row.selected = i == g_qsel;
    row.rule = true;
    row.chevron = i >= t->n_choices;
    row.icon = i < t->n_choices ? "flag" : "chat";
    row.label = i < t->n_choices ? t->choice[i] : "Type a reply...";
    y += sysui::draw_row(pt, y, row);
  }
  status(pt);
  sysui::hint_bar(pt, "back", "send", "up", "down");
}

void draw() {
  if (g_phase == Phase::Reply) {
    ui::Canvas c(hal::display::fb());
    kb().draw(c, ui::chrome::TOP_H, false);
    Painter pt(hal::display::fb());
    sysui::top_bar(pt, "Reply");
    sysui::hint_bar(pt, "cancel", "type", "", "");
    if (g_job != Job::None) {
      pt.status_line("Sending...");
      g_busy_drawn = true;
    } else if (g_msg[0]) {
      pt.text(L::MARGIN, L::TOP_H + L::PROMPT_MSG_TOP + 64, g_msg, Font::SmallBold);
    }
    return;
  }
  Painter pt(hal::display::fb());
  pt.target().clear();
  if (g_job != Job::None) {
    sysui::top_bar(pt, "Messages");
    sysui::draw_note(pt, Painter::content_rect(true), "cloud", g_job == Job::Sync ? "Checking for messages" : "Sending reply",
                     "Connecting...");
    pt.status_line("");
    sysui::hint_bar(pt, "", "", "", "");
    g_busy_drawn = true;
    return;
  }
  if (g_phase == Phase::Thread) draw_thread(pt);
  else if (g_phase == Phase::Quick) draw_quick(pt);
  else draw_threads(pt);
}

}  // namespace

void thread_key(const nt::Page& p, char* out, size_t cap) {
  snprintf(out, cap, "%s", p.thread[0] ? p.thread : (p.title[0] ? p.title : "Agent"));
}
const char* sender(const nt::Page& p) { return p.from[0] ? p.from : "Agent"; }

void format_stamp(int64_t now, int64_t then, const timeutil::Tz& tz, bool h24, char* out, size_t cap) {
  if (cap == 0) return;
  out[0] = 0;
  if (then <= 0) return;
  static const char* const kMon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const int64_t lt = timeutil::local_time(tz, then);
  const timeutil::Civil c = timeutil::civil_from_unix(lt);
  char day[24] = "", clk[16];
  if (now > 0) {
    const int64_t ln = timeutil::local_time(tz, now);
    const int64_t d0 = lt >= 0 ? lt / 86400 : -((-lt + 86399) / 86400);
    const int64_t d1 = ln >= 0 ? ln / 86400 : -((-ln + 86399) / 86400);
    if (d1 - d0 == 0) snprintf(day, sizeof day, "Today");
    else if (d1 - d0 == 1) snprintf(day, sizeof day, "Yesterday");
  }
  if (!day[0]) {
    const timeutil::Civil cn = timeutil::civil_from_unix(timeutil::local_time(tz, now > 0 ? now : then));
    if (c.year != cn.year) snprintf(day, sizeof day, "%s %d %d", kMon[(c.month - 1) % 12], c.day, c.year);
    else snprintf(day, sizeof day, "%s %d", kMon[(c.month - 1) % 12], c.day);
  }
  ui::chrome::format_clock(clk, sizeof clk, c.hour, c.minute, h24);
  // format_clock gives "6:12p"; the stamp spells it "6:12 PM".
  const size_t n = strlen(clk);
  if (!h24 && n > 0 && (clk[n - 1] == 'a' || clk[n - 1] == 'p')) {
    const char suffix = clk[n - 1];
    clk[n - 1] = 0;
    snprintf(out, cap, "%s at %s %s", day, clk, suffix == 'a' ? "AM" : "PM");
  } else {
    snprintf(out, cap, "%s at %s", day, clk);
  }
}

bool sync_pages(char* msg, size_t cap) {
  auto say_to = [&](const char* m) { if (msg && cap) snprintf(msg, cap, "%s", m); };
  if (!hal::fs::mounted()) {
    say_to("Insert a card to keep messages");
    return false;
  }
  if (!nt::configured()) {
    say_to(nt::message(nt::Err::NotConfigured));
    return false;
  }
  char why[64];
  if (!radio_up(why, sizeof why)) {
    say_to(why);
    return false;
  }
  int added = 0, sent = 0;
  const nt::Err e = nt::sync(&added, &sent);
  sys::radio::wifi_release();
  if (e != nt::Err::Ok) {
    say_to(nt::message(e));
    return false;
  }
  g_updated = now_s();
  if (msg && cap) {
    if (added > 0) snprintf(msg, cap, "%d new message%s", added, added == 1 ? "" : "s");
    else snprintf(msg, cap, "No new messages");
  }
  return true;
}

int64_t last_updated() { return g_updated; }
void open_thread(const char* key) { snprintf(g_open, sizeof g_open, "%s", key ? key : ""); }

Phase phase() { return g_phase; }
int selected() { return g_sel; }
int thread_count() { return g_nthr; }
const char* thread_title(int k) {
  static char buf[kKeyCap];  // ponytail: test hook, one title at a time
  if (k < 0 || k >= g_nthr) return "";
  thread_key(*nt::at(g_tidx[k]), buf, sizeof buf);
  return buf;
}
int thread_unread(int k) {
  if (k < 0 || k >= g_nthr) return 0;
  char key[kKeyCap];
  thread_key(*nt::at(g_tidx[k]), key, sizeof key);
  return unread_in(key);
}
bool busy() { return g_job != Job::None; }
const char* message() { return g_msg; }
int scroll() { return g_scroll; }
void reset() {
  g_phase = Phase::Threads;
  g_nthr = 0;
  g_sel = g_top = g_scroll = g_max_scroll = g_qsel = 0;
  g_key[0] = g_open[0] = g_msg[0] = 0;
  g_job = Job::None;
  g_busy_drawn = false;
  g_updated = 0;
  kb() = ui::Keyboard();
  nt::reset();
}

}  // namespace messages

namespace shell {
const ui::Screen messages_screen = {messages::enter, messages::key, messages::tick, messages::draw, messages::leave};
}  // namespace shell
}  // namespace apps
