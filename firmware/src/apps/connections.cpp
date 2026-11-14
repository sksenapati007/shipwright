// Connections screen: see connections.h. Keys: Prev/Left up, Next/Right down, Ok acts on the selected row (an account:
// ask to remove it; "Sign in with GitHub": start the device flow), Back leaves (cancels a sign-in).
#include "apps/connections.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include "apps/shell.h"
#include "apps/sysui.h"
#include "apps/wifi.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/net.h"
#include "hal/power.h"
#include "net/ghdevice.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "ui/chrome.h"
#include "ui/layout.h"

namespace apps {
namespace connections {

namespace {

namespace sec = sys::secrets;
namespace gh = net::ghdevice;
using ui::chrome::Font;
using ui::chrome::Painter;
namespace L = ui::layout;

// QR box for the verification URL: 296 px holds version 3 (29 modules + quiet zone) at 8 px per module.
constexpr int kQrBox = ui::layout::QR_BOX;
constexpr int kQrTop = ui::layout::QR_TOP;
constexpr int kBlockGap = ui::layout::BLOCK_GAP;

// One PSRAM block (about 1 KB) so no internal DRAM is spent while the screen is closed.
struct State {
  sec::Account acc[sec::kAcctMax];
  int n = 0;
  int sel = 0;
  Phase phase = Phase::List;
  bool painted = false;  // the frame of the current phase was drawn (blocking work waits for it)
  bool held_radio = false;
  char msg[80] = "";
  gh::Flow flow;
};
State* g_s = nullptr;

bool have_signin() { return gh::client_id()[0] != 0; }
int rows() { return g_s ? g_s->n + (have_signin() ? 1 : 0) : 0; }
bool sel_is_signin() { return g_s && have_signin() && g_s->sel == g_s->n; }

void say(const char* m) { snprintf(g_s->msg, sizeof g_s->msg, "%s", m ? m : ""); }

void set_phase(Phase p) {
  g_s->phase = p;
  g_s->painted = false;
  shell::mark_dirty();
}

void reload() {
  g_s->n = sec::acct_list(g_s->acc, sec::kAcctMax);
  const int r = rows();
  if (g_s->sel >= r) g_s->sel = r ? r - 1 : 0;
}

void release_radio() {
  if (g_s && g_s->held_radio) {
    sys::radio::wifi_release();
    g_s->held_radio = false;
  }
}

void enter() {
  if (!g_s) {
    void* mem = hal::power::psram_alloc(sizeof(State));
    if (!mem) return;  // draw() and key() then do nothing; Back is handled below
    g_s = new (mem) State();
  } else {
    *g_s = State();
  }
  reload();
  shell::mark_dirty();
}

void leave() {
  if (!g_s) return;
  g_s->flow.cancel();
  release_radio();
  g_s->~State();
  hal::power::psram_free_block(g_s);
  g_s = nullptr;
}

void begin_signin() {
  say("");
  const sys::radio::Status st = sys::radio::wifi_acquire();
  if (st != sys::radio::Status::Ok) {
    say(sys::radio::message(st));
    set_phase(Phase::Result);
    return;
  }
  g_s->held_radio = true;
  set_phase(Phase::Starting);
}

void key(input::Key k, bool held) {
  if (!g_s) {
    if (k == input::Key::Back && !held) shell::pop();
    return;
  }
  if (held) return;
  switch (g_s->phase) {
    case Phase::Starting:
      return;  // blocking work in tick()
    case Phase::Code:
      if (k == input::Key::Back) {
        g_s->flow.cancel();
        release_radio();
        say("Sign-in cancelled");
        reload();
        set_phase(Phase::List);
      }
      return;
    case Phase::Result:
      if (k == input::Key::Back || k == input::Key::Ok) {
        reload();
        set_phase(Phase::List);
      }
      return;
    case Phase::Confirm:
      if (k == input::Key::Ok) {
        char nm[sec::kAcctNameMax + 1];
        snprintf(nm, sizeof nm, "%s", g_s->acc[g_s->sel].name);
        char m[80];
        snprintf(m, sizeof m, "Removed %s", g_s->acc[g_s->sel].label[0] ? g_s->acc[g_s->sel].label : nm);
        sec::acct_del(nm);
        reload();
        say(m);
        set_phase(Phase::List);
      } else if (k == input::Key::Back) {
        set_phase(Phase::List);
      }
      return;
    case Phase::List:
      break;
  }
  const int r = rows();
  switch (k) {
    case input::Key::Back: shell::pop(); return;
    case input::Key::Prev:
    case input::Key::Left:
      if (r) g_s->sel = (g_s->sel + r - 1) % r;
      say("");
      shell::mark_dirty();
      return;
    case input::Key::Next:
    case input::Key::Right:
      if (r) g_s->sel = (g_s->sel + 1) % r;
      say("");
      shell::mark_dirty();
      return;
    case input::Key::Ok:
      if (!r) return;
      if (sel_is_signin()) begin_signin();
      else set_phase(Phase::Confirm);
      return;
    default: return;
  }
}

void tick() {
  if (!g_s) return;
  if (g_s->phase == Phase::Starting && g_s->painted) {
    // Radio up, then join a remembered network, then ask GitHub for the code.
    if (!hal::net::joined() && !wifi::autojoin()) {
      release_radio();
      say("Not connected to Wi-Fi");
      set_phase(Phase::Result);
      return;
    }
    const gh::Err e = g_s->flow.start();
    if (e != gh::Err::Ok) {
      release_radio();
      say(gh::message(e));
      set_phase(Phase::Result);
      return;
    }
    set_phase(Phase::Code);
    return;
  }
  if (g_s->phase == Phase::Code && g_s->painted) {
    const gh::Flow::State st = g_s->flow.step();
    if (st == gh::Flow::State::Done) {
      release_radio();
      reload();
      say("Signed in to GitHub");
      set_phase(Phase::Result);
    } else if (st == gh::Flow::State::Failed) {
      release_radio();
      say(gh::message(g_s->flow.error()));
      set_phase(Phase::Result);
    }
  }
}

void draw_list(Painter& p) {
  sysui::top_bar(p, "Connections");
  const ui::chrome::Rect c = Painter::content_rect(true);
  const int per = c.h / sysui::ROW2_H;
  const int total = rows();
  int top = 0;
  if (g_s->sel >= per) top = g_s->sel - per + 1;
  if (g_s->n == 0) {
    const int off = have_signin() ? sysui::ROW2_H : 0;  // the sign-in row is drawn above the note
    sysui::draw_note(p, ui::chrome::Rect{c.x, c.y + off, c.w, c.h - off}, "github", "No accounts yet",
                     have_signin() ? "Sign in with GitHub below," : "Add a token in Harbor.",
                     have_signin() ? "or add a token in Harbor." : "Tokens stay on this device.");
  }
  int y = c.y;
  for (int i = top; i < total && i < top + per; i++) {
    sysui::Row row;
    row.two_line = true;
    row.rule = true;
    row.selected = i == g_s->sel;
    row.chevron = false;
    char sub[64];
    if (i < g_s->n) {
      const sec::Account& a = g_s->acc[i];
      row.icon = !strcmp(a.name, gh::kAccountName) ? "github" : "info";
      row.label = a.label[0] ? a.label : a.name;
      if (a.hosts > 1) snprintf(sub, sizeof sub, "%s +%d more", a.host, a.hosts - 1);
      else snprintf(sub, sizeof sub, "%s", a.host);
      row.sub = sub;
    } else {
      row.icon = "github";
      row.label = "Sign in with GitHub";
      row.sub = "Scan a code with your phone";
    }
    y += sysui::draw_row(p, y, row);
  }
  char st[96] = "";
  if (g_s->msg[0]) snprintf(st, sizeof st, "%s", g_s->msg);
  else if (!have_signin()) snprintf(st, sizeof st, "Add a token in Harbor");
  else snprintf(st, sizeof st, "Tokens are stored on this device only");
  p.status_line(st);
  const bool signin = sel_is_signin();
  sysui::hint_bar(p, "back", total ? (signin ? "sign in" : "remove") : "", total > 1 ? "up" : "", total > 1 ? "down" : "");
}

void draw_code(Painter& p) {
  sysui::top_bar(p, "GitHub sign-in");
  const ui::chrome::Rect c = Painter::content_rect();
  const gh::Code& code = g_s->flow.code();
  const int axis = L::SCREEN_W / 2;
  int y = c.y + kQrTop;
  gfx::qr_draw(p.target(), L::center_x(kQrBox), y, kQrBox, code.uri);
  y += kQrBox + kBlockGap;
  p.text_centered(axis, y, "Open the link, then enter", Font::Body);
  y += p.line_h(Font::Body) + L::NOTE_LINE_GAP;
  p.text_centered(axis, y, code.user_code, Font::LargeBold);
  y += p.line_h(Font::LargeBold) + kBlockGap;
  char fit[64];
  p.fit(code.uri, Font::Small, L::CONTENT_W, fit, sizeof fit);
  p.text_centered(axis, y, fit, Font::Small);
  y += p.line_h(Font::Small) + L::NOTE_LINE_GAP;
  char ex[48];
  snprintf(ex, sizeof ex, "Waiting for approval. Expires in %u min.", (unsigned)((g_s->flow.seconds_left() + 59) / 60));
  p.text_centered(axis, y, ex, Font::Small);
  sysui::hint_bar(p, "cancel", "", "", "");
}

void draw() {
  if (!g_s) {
    Painter p(hal::display::fb());
    p.target().clear();
    sysui::top_bar(p, "Connections");
    sysui::draw_note(p, Painter::content_rect(), "info", "Low memory", "Close something and try again.");
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  switch (g_s->phase) {
    case Phase::Starting:
      sysui::top_bar(p, "GitHub sign-in");
      sysui::draw_note(p, Painter::content_rect(), "github", "Contacting GitHub", "Connecting...");
      sysui::hint_bar(p, "", "", "", "");
      break;
    case Phase::Code: draw_code(p); break;
    case Phase::Confirm: {
      sysui::top_bar(p, "Connections");
      const sec::Account& a = g_s->acc[g_s->sel];
      char h[64];
      snprintf(h, sizeof h, "Remove %.40s?", a.label[0] ? a.label : a.name);
      sysui::draw_note(p, Painter::content_rect(), "github", h, "The saved token is deleted from this device.",
                       "Ships using it will ask you to sign in again.");
      sysui::hint_bar(p, "cancel", "remove", "", "");
      break;
    }
    case Phase::Result:
      sysui::top_bar(p, "Connections");
      sysui::draw_note(p, Painter::content_rect(), "github", g_s->msg[0] ? g_s->msg : "Done", "Press Back to return.");
      sysui::hint_bar(p, "back", "ok", "", "");
      break;
    case Phase::List: draw_list(p); break;
  }
  g_s->painted = true;
}

}  // namespace

Phase phase() { return g_s ? g_s->phase : Phase::List; }
int count() { return g_s ? g_s->n : 0; }
const char* name_at(int i) { return g_s && i >= 0 && i < g_s->n ? g_s->acc[i].name : ""; }
const char* label_at(int i) { return g_s && i >= 0 && i < g_s->n ? g_s->acc[i].label : ""; }
const char* host_at(int i) { return g_s && i >= 0 && i < g_s->n ? g_s->acc[i].host : ""; }
int selected() { return g_s ? g_s->sel : 0; }
bool signin_available() { return have_signin(); }
const char* message() { return g_s ? g_s->msg : ""; }
void reset() { g_s = nullptr; }

}  // namespace connections

namespace shell {
const ui::Screen connections_screen = {connections::enter, connections::key, connections::tick, connections::draw,
                                       connections::leave};
}  // namespace shell
}  // namespace apps
