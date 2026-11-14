#include "apps/pages.h"

#include <stdio.h>
#include <string.h>

#include "apps/reader.h"
#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "lua/ship_screen.h"
#include "net/ntfy.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "sys/timeutil.h"
#include "ui/widgets.h"

namespace apps {
namespace pages {
namespace {

namespace nt = net::ntfy;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;
namespace sh = apps::shell;

enum class Job : uint8_t { None, Check, Choice, Text };

Phase g_phase = Phase::List;
int g_sel = 0, g_top = 0;
int g_dsel = 0;               // detail: highlighted row
char g_id[nt::kIdCap] = "";   // page open in the detail screen
char g_msg[72] = "";
Job g_job = Job::None;
int g_job_choice = 0;
bool g_busy_drawn = false;
uint32_t g_auto_last = 0;
bool g_auto_started = false;
enum class Bg : uint8_t { Idle, Send, Poll };  // background check: radio is held between the steps Send and Poll
Bg g_bg = Bg::Idle;
constexpr uint32_t kBgJoinMs = 6000;  // the longest the UI loop waits for the join step
ui::Dialog g_menu;
const char* const kDelOpts[2] = {"Delete", "Cancel"};

ui::Keyboard& kb() { return ui::shared_keyboard(); }
int64_t now_s() { return hal::clock::rtc_ok() ? (int64_t)hal::clock::now() : 0; }
void say(const char* m) { snprintf(g_msg, sizeof g_msg, "%s", m ? m : ""); }
bool auto_on() { return sys::settings::get_bool("pages.auto"); }

// Screens the background check never interrupts: the reader (page turns) and a running ship.
bool busy_screen() {
  const ui::Screen* t = sh::stack().top();
  return t == &book_reader::reader_screen || t == &lua::ship_screen::screen;
}
void bg_abort() {
  if (g_bg == Bg::Idle) return;
  sys::radio::wifi_release();
  g_bg = Bg::Idle;
}

// Rows before the first page on the list.
constexpr int kActionRows = 2;
int n_rows() { return kActionRows + nt::count(); }
int row_height(int i) { return i < kActionRows ? sysui::ROW1_H : sysui::ROW2_H; }
const nt::Page* page_row(int i) { return i >= kActionRows ? nt::at(i - kActionRows) : nullptr; }

// Detail rows: the choices, then (free text pages) the typed reply. None once answered.
int detail_rows(const nt::Page& p) { return p.answered ? 0 : p.n_choices + (p.free_text ? 1 : 0); }

// Radio for one network job. Returns false (with `why`) when the radio or Wi-Fi is not available.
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

void run_check() {
  if (!hal::fs::mounted()) {
    say("Insert a card to keep pages");
    return;
  }
  if (!nt::configured()) {
    say(nt::message(nt::Err::NotConfigured));
    return;
  }
  char why[64];
  if (!radio_up(why, sizeof why)) {
    say(why);
    return;
  }
  int added = 0, sent = 0;
  const nt::Err e = nt::sync(&added, &sent);
  sys::radio::wifi_release();
  if (e != nt::Err::Ok) {
    say(nt::message(e));
    return;
  }
  if (added > 0) snprintf(g_msg, sizeof g_msg, "%d new page%s", added, added == 1 ? "" : "s");
  else say("No new pages");
  g_sel = kActionRows;  // the newest page
  g_top = 0;
}

void run_answer(int choice, const char* text) {
  if (!hal::fs::mounted()) {
    say("Insert a card to answer");
    return;
  }
  char why[64];
  // Answer first, so the answer is stored whatever the network does; reply() delivers when the link is up.
  const bool up = radio_up(why, sizeof why);
  const nt::Err e = nt::reply(g_id, choice, text);
  if (up) sys::radio::wifi_release();
  if (e == nt::Err::Ok) say("Answer sent");
  else if (e == nt::Err::Offline || e == nt::Err::Http) say("Saved. Will send when online");
  else say(nt::message(e));
  g_phase = Phase::Detail;
}

void open_detail(const nt::Page& p) {
  snprintf(g_id, sizeof g_id, "%s", p.id);
  nt::mark_read(p.id);
  g_dsel = 0;
  g_phase = Phase::Detail;
}

void enter() {
  g_phase = Phase::List;
  g_msg[0] = 0;
  g_job = Job::None;
  nt::reset();  // the card may have changed (USB drive, Harbor)
  nt::load();
  if (g_sel >= n_rows()) g_sel = n_rows() - 1;
  if (g_sel < 0) g_sel = 0;
  shell::mark_dirty();
}
void leave() { g_job = Job::None; }

void tick() {
  if (g_job == Job::None || !g_busy_drawn) return;  // the busy frame must be on screen first
  const Job j = g_job;
  g_job = Job::None;
  if (j == Job::Check) run_check();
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

void key_list(input::Key k, bool held) {
  if (held) return;
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Prev:
    case input::Key::Left: g_sel = g_sel == 0 ? n_rows() - 1 : g_sel - 1; break;
    case input::Key::Next:
    case input::Key::Right: g_sel = g_sel + 1 >= n_rows() ? 0 : g_sel + 1; break;
    case input::Key::Ok:
      if (g_sel == 0) {
        start(Job::Check);
      } else if (g_sel == 1) {
        sys::settings::set_bool("pages.auto", !auto_on());
        sys::settings::save();
      } else if (const nt::Page* p = page_row(g_sel)) {
        open_detail(*p);
      }
      break;
    default: return;
  }
  shell::mark_dirty();
}

void key_detail(input::Key k, bool held) {
  const nt::Page* p = nt::find(g_id);
  if (!p) {
    g_phase = Phase::List;
    shell::mark_dirty();
    return;
  }
  const int rows = detail_rows(*p);
  if (held) {
    if (k == input::Key::Ok) {
      g_menu.open("Delete this page?", "", kDelOpts, 2, 1);
      g_phase = Phase::Confirm;
      shell::mark_dirty();
    }
    return;
  }
  g_msg[0] = 0;
  switch (k) {
    case input::Key::Back:
      g_phase = Phase::List;
      break;
    case input::Key::Prev:
    case input::Key::Left:
      if (rows > 0) g_dsel = g_dsel == 0 ? rows - 1 : g_dsel - 1;
      break;
    case input::Key::Next:
    case input::Key::Right:
      if (rows > 0) g_dsel = g_dsel + 1 >= rows ? 0 : g_dsel + 1;
      break;
    case input::Key::Ok:
      if (rows == 0) break;
      if (g_dsel < p->n_choices) {
        start(Job::Choice, g_dsel);
      } else {  // the typed reply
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
    g_phase = Phase::Detail;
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
    case Phase::List: key_list(k, held); return;
    case Phase::Detail: key_detail(k, held); return;
    case Phase::Reply: key_reply(k, held); return;
    case Phase::Confirm: {
      if (held) return;
      const ui::Dialog::Result r = g_menu.key(k);
      if (r.kind == ui::Dialog::Kind::Cancel || (r.kind == ui::Dialog::Kind::Chosen && r.index == 1)) {
        g_phase = Phase::Detail;
      } else if (r.kind == ui::Dialog::Kind::Chosen) {
        if (nt::remove(g_id)) say("Deleted");
        else say("Could not save");
        if (g_sel >= n_rows()) g_sel = n_rows() - 1;
        g_phase = Phase::List;
      }
      shell::mark_dirty();
      return;
    }
  }
}

// ---- drawing ----
void page_sub(char* out, size_t cap, const nt::Page& p, Painter& pt) {
  char age[32], body[nt::kBodyCap];
  timeutil::format_age(now_s(), p.time, age, sizeof age);
  size_t j = 0;
  for (size_t i = 0; p.body[i] && j < sizeof body - 1; i++) body[j++] = (unsigned char)p.body[i] < 0x20 ? ' ' : p.body[i];
  body[j] = 0;
  char line[nt::kBodyCap + 48];
  snprintf(line, sizeof line, "%s \xC2\xB7 %s", age, body);
  pt.fit(line, Font::Small, L::RIGHT_X - L::TEXT_X - 70, out, cap);
}

void draw_list(Painter& pt) {
  sysui::top_bar(pt, "Pages");
  const ui::chrome::Rect r = Painter::content_rect(true);
  const int n = n_rows();
  if (g_sel < g_top) g_top = g_sel;
  for (;;) {  // scroll the minimum that keeps the selection fully visible (rows have two heights)
    int y = 0;
    for (int i = g_top; i <= g_sel; i++) y += row_height(i);
    if (y <= r.h || g_top >= g_sel) break;
    g_top++;
  }
  int y = r.y;
  for (int i = g_top; i < n && y + row_height(i) <= r.y + r.h; i++) {
    sysui::Row row;
    char sub[96], title[96];
    row.selected = i == g_sel;
    row.rule = true;
    if (i == 0) {
      row.icon = "cloud";
      row.label = "Check now";
    } else if (i == 1) {
      row.icon = "timer";
      row.label = "Auto-check every 15 min";
      row.trail = auto_on() ? "on" : "off";
      row.chevron = false;
    } else {
      const nt::Page* p = page_row(i);
      page_sub(sub, sizeof sub, *p, pt);
      pt.fit(p->title, Font::BodyBold, L::RIGHT_X - L::TEXT_X - 70, title, sizeof title);
      row.icon = p->answered ? "inbox" : "message";
      row.label = title;
      row.sub = sub;
      row.two_line = true;
      row.trail = !p->read ? "new" : p->answered ? (p->pending ? "queued" : "done") : nullptr;
      row.chevron = false;
    }
    y += sysui::draw_row(pt, y, row);
  }
  if (nt::count() == 0 && n_rows() == kActionRows) {
    const char* t = !hal::fs::mounted() ? "Pages are kept on the SD card. Insert one first."
                    : !nt::configured() ? "Pages are not set up. Open Harbor and choose Set up Pages."
                                        : "No pages yet. Choose Check now.";
    sysui::draw_para(pt, L::MARGIN, y + 20, L::CONTENT_W, t);
  }
  char st[96];
  if (g_msg[0]) snprintf(st, sizeof st, "%s", g_msg);
  else if (nt::pending_count() > 0) snprintf(st, sizeof st, "%d answer%s waiting to send", nt::pending_count(), nt::pending_count() == 1 ? "" : "s");
  else snprintf(st, sizeof st, "%d page%s, %d new", nt::count(), nt::count() == 1 ? "" : "s", nt::unread());
  pt.status_line(st);
  sysui::hint_bar(pt, "home", g_sel == 1 ? "toggle" : g_sel == 0 ? "check" : "open", "up", "down");
}

// The body as paragraphs: sysui::draw_para wraps words but does not break lines, so split on '\n' here.
int draw_body(Painter& pt, int y, const char* body) {
  char line[nt::kBodyCap];
  const char* s = body;
  while (*s) {
    const char* nl = strchr(s, '\n');
    const size_t n = nl ? (size_t)(nl - s) : strlen(s);
    memcpy(line, s, n);
    line[n] = 0;
    if (n) y = sysui::draw_para(pt, L::MARGIN, y, L::CONTENT_W, line);
    else y += pt.line_h(Font::Body) / 2;  // a blank line
    s += n;
    if (*s == '\n') s++;
  }
  return y;
}

void draw_detail(Painter& pt) {
  sysui::top_bar(pt, "Page");
  const nt::Page* p = nt::find(g_id);
  if (!p) return;
  const ui::chrome::Rect r = Painter::content_rect(true);
  int y = r.y + 12;
  char buf[96], age[40];
  pt.fit(p->title, Font::LargeBold, L::CONTENT_W, buf, sizeof buf);
  pt.text(L::MARGIN, y, buf, Font::LargeBold);
  y += pt.line_h(Font::LargeBold) + 2;
  timeutil::format_age(now_s(), p->time, age, sizeof age);
  pt.text(L::MARGIN, y, age, Font::Small);
  y += pt.line_h(Font::Small) + 10;
  if (p->body[0]) y = draw_body(pt, y, p->body) + 12;
  if (p->answered) {
    y += sysui::draw_section(pt, y, p->pending ? "Your answer (waiting to send)" : "Your answer (sent)");
    pt.fit(p->answer, Font::BodyBold, L::CONTENT_W, buf, sizeof buf);
    pt.text(L::MARGIN, y + 8, buf, Font::BodyBold);
  } else {
    y += sysui::draw_section(pt, y, "Answer");
    const int rows = detail_rows(*p);
    for (int i = 0; i < rows; i++) {
      sysui::Row row;
      row.selected = i == g_dsel;
      row.rule = true;
      row.chevron = false;
      if (i < p->n_choices) {
        row.icon = "flag";
        row.label = p->choice[i];
      } else {
        row.icon = "chat";
        row.label = "Type a reply...";
        row.chevron = true;
      }
      y += sysui::draw_row(pt, y, row);
    }
  }
  pt.status_line(g_msg[0] ? g_msg : p->answered ? "Hold OK: delete" : "Hold OK: delete   OK: answer");
  sysui::hint_bar(pt, "back", p->answered ? "" : "answer", p->answered ? "" : "up", p->answered ? "" : "down");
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
    sysui::top_bar(pt, "Pages");
    sysui::draw_note(pt, Painter::content_rect(true), "cloud", g_job == Job::Check ? "Checking for pages" : "Sending answer",
                     "Connecting...");
    pt.status_line("");
    sysui::hint_bar(pt, "", "", "", "");
    g_busy_drawn = true;
    return;
  }
  if (g_phase == Phase::Detail || g_phase == Phase::Confirm) draw_detail(pt);
  else draw_list(pt);
  if (g_phase == Phase::Confirm) {
    ui::Canvas c(hal::display::fb());
    g_menu.draw(c);
  }
}

}  // namespace

Phase phase() { return g_phase; }
int selected() { return g_sel; }
int detail_choice() { return g_dsel; }
bool busy() { return g_job != Job::None; }
const char* message() { return g_msg; }
void reset() {
  g_phase = Phase::List;
  g_sel = g_top = g_dsel = 0;
  g_id[0] = g_msg[0] = 0;
  g_job = Job::None;
  g_busy_drawn = false;
  g_auto_last = 0;
  g_auto_started = false;
  g_bg = Bg::Idle;
  g_menu = ui::Dialog();
  kb() = ui::Keyboard();
  nt::reset();
}

// One step of the background check per call, so the UI loop never waits for a whole sync (join + POSTs + GET can take
// many seconds): Join, one queued answer per Send step, Poll, Done. Nothing runs while the user is reading a book or
// running a ship (the check stays due and starts at the next calm moment); a sequence the user walks into is aborted
// and the radio released.
int background_tick() {
  if (!auto_on()) {
    g_auto_started = false;  // the 15 minutes count from when auto-check is switched on
    bg_abort();
    return 0;
  }
  const uint32_t now = hal::clock::millis();
  if (!g_auto_started) {
    g_auto_started = true;
    g_auto_last = now;
    return 0;
  }
  if (g_bg == Bg::Idle && (uint32_t)(now - g_auto_last) < kAutoEveryMs) return 0;
  if (busy_screen()) {
    bg_abort();  // due, but not now: g_auto_last is untouched, so it starts when the screen is calm
    return 0;
  }
  switch (g_bg) {
    case Bg::Idle: {
      if (!hal::fs::mounted() || !nt::configured()) {
        g_auto_last = now;
        return 0;
      }
      if (sys::radio::wifi_acquire() != sys::radio::Status::Ok) {
        g_auto_last = now;
        return 0;
      }
      if (!hal::net::joined() && !apps::wifi::autojoin(kBgJoinMs)) {
        sys::radio::wifi_release();
        g_auto_last = now;
        return 0;
      }
      g_bg = Bg::Send;
      return 0;
    }
    case Bg::Send: {
      int sent = 0;
      const nt::Err e = nt::send_pending(&sent, 1);
      if (e != nt::Err::Ok) g_bg = Bg::Poll;  // a failed delivery stays queued for the next check; look for pages anyway
      else if (nt::pending_count() == 0) g_bg = Bg::Poll;
      return 0;
    }
    case Bg::Poll: {
      int added = 0;
      nt::poll(&added);
      sys::radio::wifi_release();
      g_bg = Bg::Idle;
      g_auto_last = hal::clock::millis();
      return added;
    }
  }
  return 0;
}

}  // namespace pages

namespace shell {
const ui::Screen pages_screen = {pages::enter, pages::key, pages::tick, pages::draw, pages::leave};
}  // namespace shell
}  // namespace apps
