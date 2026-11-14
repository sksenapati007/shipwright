// Wi-Fi app (plan Phase 5, task 5B). Chrome look (Phase 4.5): top bar "Wi-Fi", two-line rows (SSID bold over
// "saved . strong"), signal bars per row, key-hint bar. Flow: enter -> scan -> list; Ok joins (saved: stored
// password; open: none; new secured: on-screen keyboard); a successful secured join is remembered in sw_sec;
// hold Ok on a saved row forgets it (confirm); hold Next rescans. The radio is held while the screen is open
// (sys::radio), released on leave (Wi-Fi then lingers 60 s). Passwords are never logged.
#include "apps/wifi.h"

#include <stdio.h>
#include <string.h>

#include "apps/shell.h"
#include "apps/sysui.h"
#include "gfx/target.h"
#include "hal/display.h"
#include "hal/net.h"
#include "sys/radio.h"
#include "sys/secrets.h"
#include "ui/chrome.h"
#include "ui/widgets.h"

namespace apps {
namespace wifi {

namespace {

using ui::chrome::Font;
using ui::chrome::Painter;
namespace sec = sys::secrets;

constexpr int kMaxScan = 24;
constexpr int kMaxRows = kMaxScan + sec::kWifiMax;
constexpr uint32_t kJoinMs = 15000;

struct Net {
  char ssid[sec::kSsidMax + 1];
  int8_t rssi;  // 0 when out of range
  bool open, saved, in_range;
};

Net g_rows[kMaxRows];
int g_n = 0;
hal::net::Ap g_aps[kMaxScan];
int g_naps = 0;
int g_sel = 0, g_top = 0;
Phase g_phase = Phase::Scan;
bool g_painted = false;  // the current phase has been drawn once (so "Scanning..." shows before the blocking work)
bool g_held = false;     // this screen holds a radio reference
char g_msg[72] = "";
char g_conn[sec::kSsidMax + 1] = "";
char g_target[sec::kSsidMax + 1] = "";  // network being joined / forgotten
char g_psk[sec::kPskMax + 1] = "";
bool g_target_open = false;
ui::Keyboard g_kb;

void set_phase(Phase p) {
  g_phase = p;
  g_painted = false;
  shell::mark_dirty();
}

void say(const char* m) {
  snprintf(g_msg, sizeof g_msg, "%s", m);
  shell::mark_dirty();
}

bool connected(const char* ssid) { return g_conn[0] && !strcmp(g_conn, ssid) && hal::net::joined(); }

const char* strength_word(int bars) { return bars >= 4 ? "strong" : bars == 3 ? "good" : bars == 2 ? "fair" : "weak"; }

void build_rows() {
  g_n = 0;
  for (int i = 0; i < g_naps && g_n < kMaxScan; i++) {  // g_aps is sorted strongest first: later duplicates are weaker
    if (!g_aps[i].ssid[0]) continue;
    bool dup = false;
    for (int j = 0; j < g_n; j++)
      if (!strcmp(g_rows[j].ssid, g_aps[i].ssid)) dup = true;
    if (dup) continue;
    Net& r = g_rows[g_n++];
    snprintf(r.ssid, sizeof r.ssid, "%s", g_aps[i].ssid);
    r.rssi = g_aps[i].rssi;
    r.open = g_aps[i].open;
    r.in_range = true;
    r.saved = sec::wifi_find(r.ssid, nullptr);
  }
  sec::Wifi saved[sec::kWifiMax];
  const int ns = sec::wifi_list(saved, sec::kWifiMax);
  for (int i = ns - 1; i >= 0; i--) {  // remembered networks out of range, newest first
    bool seen = false;
    for (int j = 0; j < g_n; j++)
      if (!strcmp(g_rows[j].ssid, saved[i].ssid)) seen = true;
    if (seen || g_n >= kMaxRows) continue;
    Net& r = g_rows[g_n++];
    snprintf(r.ssid, sizeof r.ssid, "%s", saved[i].ssid);
    r.rssi = 0;
    r.open = saved[i].psk[0] == 0;
    r.in_range = false;
    r.saved = true;
  }
  if (g_sel >= g_n) g_sel = g_n - 1;
  if (g_sel < 0) g_sel = 0;
}

void do_scan() {
  g_naps = sys::radio::scan(g_aps, kMaxScan);
  if (g_naps < 0) g_naps = 0;
  for (int i = 1; i < g_naps; i++)  // insertion sort, strongest first
    for (int j = i; j > 0 && g_aps[j].rssi > g_aps[j - 1].rssi; j--) {
      const hal::net::Ap t = g_aps[j];
      g_aps[j] = g_aps[j - 1];
      g_aps[j - 1] = t;
    }
  build_rows();
  if (g_naps == 0 && g_n == 0) say("No networks found");
  set_phase(Phase::List);
}

void start_join(const char* ssid, const char* psk, bool open) {
  snprintf(g_target, sizeof g_target, "%s", ssid);
  snprintf(g_psk, sizeof g_psk, "%s", psk);
  g_target_open = open;
  g_msg[0] = 0;
  set_phase(Phase::Join);
}

void do_join() {
  const bool was_saved = sec::wifi_find(g_target, nullptr);
  const bool ok = sys::radio::join(g_target, g_psk, kJoinMs);
  char m[72];
  if (ok) {
    snprintf(g_conn, sizeof g_conn, "%s", g_target);
    snprintf(m, sizeof m, "Connected to %s", g_target);
    if (!g_target_open) {
      const sec::Result r = sec::wifi_save(g_target, g_psk);
      if (r != sec::Result::Ok) snprintf(m, sizeof m, "Connected, not saved: %s", sec::message(r));
    }
  } else {
    snprintf(m, sizeof m, was_saved ? "Could not join %s" : "Could not join %s: check the password", g_target);
  }
  memset(g_psk, 0, sizeof g_psk);  // the password lives only as long as the join
  build_rows();
  say(m);
  set_phase(Phase::List);
}

// Password submit: false (with a message) when the text cannot be a WPA passphrase.
bool submit_password(const char* text) {
  const size_t n = strlen(text);
  if (n < 8 || n > sec::kPskMax) {
    say("Password must be 8 to 63 characters");
    return false;
  }
  if (!sec::psk_ok(text)) {
    say("Password has unsupported characters");
    return false;
  }
  start_join(g_target, text, false);
  return true;
}

void enter() {
  g_msg[0] = 0;
  g_sel = g_top = 0;
  g_n = g_naps = 0;
  if (!g_held) {
    const sys::radio::Status st = sys::radio::wifi_acquire();
    g_held = st == sys::radio::Status::Ok;
    if (!g_held) {
      say(sys::radio::message(st));
      set_phase(Phase::List);
      return;
    }
  }
  set_phase(Phase::Scan);
}

void leave() {
  if (g_held) sys::radio::wifi_release();
  g_held = false;
  memset(g_psk, 0, sizeof g_psk);
}

void tick() {
  if (!g_painted) return;
  if (g_phase == Phase::Scan) do_scan();
  else if (g_phase == Phase::Join) do_join();
}

void move(int d) {
  if (g_n == 0) return;
  g_sel = (g_sel + d + g_n) % g_n;
  g_msg[0] = 0;
  shell::mark_dirty();
}

void key_list(input::Key k, bool held) {
  switch (k) {
    case input::Key::Back:
      if (!held) shell::pop();
      return;
    case input::Key::Prev:
    case input::Key::Left:
      if (!held) move(-1);
      return;
    case input::Key::Next:
    case input::Key::Right:
      if (held) {
        if (g_held) {
          g_msg[0] = 0;
          set_phase(Phase::Scan);
        }
      } else {
        move(1);
      }
      return;
    case input::Key::Ok: {
      if (g_n == 0) return;
      const Net& r = g_rows[g_sel];
      if (held) {
        if (r.saved) {
          snprintf(g_target, sizeof g_target, "%s", r.ssid);
          set_phase(Phase::Forget);
        }
        return;
      }
      if (!g_held) return;
      if (connected(r.ssid)) {
        say("Already connected");
        return;
      }
      if (!r.in_range) {
        say("Not in range");
        return;
      }
      sec::Wifi w;
      if (r.saved && sec::wifi_find(r.ssid, &w)) {
        start_join(r.ssid, w.psk, w.psk[0] == 0);
        memset(&w, 0, sizeof w);
      } else if (r.open) {
        start_join(r.ssid, "", true);
      } else {
        snprintf(g_target, sizeof g_target, "%s", r.ssid);
        char prompt[48];
        snprintf(prompt, sizeof prompt, "Password: %.30s", r.ssid);
        g_kb.open(prompt, "", sec::kPskMax, true);
        g_msg[0] = 0;
        set_phase(Phase::Password);
      }
      return;
    }
    default: return;
  }
}

void key(input::Key k, bool held) {
  switch (g_phase) {
    case Phase::Scan:
    case Phase::Join:
      return;  // blocking work in tick(); keys are ignored meanwhile
    case Phase::List: key_list(k, held); return;
    case Phase::Password: {
      const ui::Keyboard::Result r = g_kb.key(k, held);
      if (r == ui::Keyboard::Result::Cancel) {
        g_msg[0] = 0;
        set_phase(Phase::List);
      } else if (r == ui::Keyboard::Result::Submit) {
        submit_password(g_kb.text());
      } else if (r == ui::Keyboard::Result::Changed) {
        g_msg[0] = 0;
        shell::mark_dirty();
      }
      return;
    }
    case Phase::Forget:
      if (held) return;
      if (k == input::Key::Ok) {
        sec::wifi_forget(g_target);
        if (!strcmp(g_conn, g_target)) {
          sys::radio::disconnect();
          g_conn[0] = 0;
        }
        build_rows();
        char m[72];
        snprintf(m, sizeof m, "Forgot %s", g_target);
        say(m);
        set_phase(Phase::List);
      } else if (k == input::Key::Back) {
        set_phase(Phase::List);
      }
      return;
  }
}

// Signal bars at (x, y), 22 x 14, in the row's ink (the chrome icon is black only; selected rows are inverted).
void draw_bars(gfx::Target& t, int x, int y, int bars, gfx::Ink ink) {
  const int bw = 4, gap = 2, base = y + 14;
  for (int i = 0; i < 4; i++) {
    const int h = 4 + i * 3;
    const int bx = x + i * (bw + gap);
    if (i < bars) t.fill(bx, base - h, bw, h, ink);
    else t.fill(bx, base - 2, bw, 2, ink);
  }
}

void draw_centered_note(Painter& p, const char* l1, const char* l2) {
  const ui::chrome::Rect c = Painter::content_rect();
  const int x = ui::chrome::MARGIN, w = gfx::W - 2 * ui::chrome::MARGIN;
  int y = c.y + 60;
  sysui::draw_icon_ink(p.target(), x, y, "wifi", false, 2);
  y += gfx::ICON_PX_2X + 20;
  y = sysui::draw_para(p, x, y, w, l1, Font::LargeBold) + 10;
  if (l2 && l2[0]) sysui::draw_para(p, x, y, w, l2, Font::Body);
}

void draw_list(Painter& p) {
  sysui::top_bar(p, "Wi-Fi");
  const bool has_status = true;
  const ui::chrome::Rect r = Painter::content_rect(has_status);
  const int rows = r.h / sysui::ROW2_H;
  if (g_sel < g_top) g_top = g_sel;
  if (g_sel >= g_top + rows) g_top = g_sel - rows + 1;
  int y = r.y;
  for (int i = g_top; i < g_n && i < g_top + rows; i++) {
    const Net& n = g_rows[i];
    const int bars = n.in_range ? sys::radio::bars_from_rssi(n.rssi) : -1;
    char sub[48];
    const char* kind = connected(n.ssid) ? "connected" : n.saved ? "saved" : n.open ? "open" : "secured";
    snprintf(sub, sizeof sub, "%s \xC2\xB7 %s", kind, n.in_range ? strength_word(bars) : "not in range");
    sysui::Row row;
    row.icon = "wifi";
    row.label = n.ssid;
    row.sub = sub;
    row.two_line = true;
    row.rule = true;
    row.chevron = false;
    row.selected = i == g_sel;
    const int h = sysui::draw_row(p, y, row);
    if (bars >= 0) draw_bars(p.target(), gfx::W - ui::chrome::MARGIN - 22, y + (h - 14) / 2, bars,
                             row.selected ? gfx::Ink::White : gfx::Ink::Black);
    y += h;
  }
  const char* hint = g_msg[0] ? g_msg
                     : g_n && g_rows[g_sel].saved ? "Hold Ok: forget   Hold Next: rescan"
                                                  : "Hold Next: rescan";
  p.status_line(hint);
  sysui::hint_bar(p, "back", g_n ? "join" : "", "up", "down");
}

void draw() {
  if (g_phase == Phase::Password) {
    ui::Canvas c(hal::display::fb());
    g_kb.draw(c, ui::chrome::TOP_H, false);
    Painter p(hal::display::fb());  // the SDK keyboard's prompt slot draws nothing on this target: draw it here
    sysui::top_bar(p, "Wi-Fi");
    sysui::hint_bar(p, "cancel", "type", "", "");
    char prompt[48];
    snprintf(prompt, sizeof prompt, "Password: %.30s", g_target);
    char shown[48];
    p.fit(prompt, Font::BodyBold, gfx::W - 32, shown, sizeof shown);
    p.text(16, ui::chrome::TOP_H + 18, shown, Font::BodyBold);
    if (g_msg[0]) p.text(16, ui::chrome::TOP_H + 118, g_msg, Font::SmallBold);
    g_painted = true;
    return;
  }
  Painter p(hal::display::fb());
  p.target().clear();
  char buf[80];
  switch (g_phase) {
    case Phase::Scan:
      sysui::top_bar(p, "Wi-Fi");
      draw_centered_note(p, "Scanning for networks...", nullptr);
      sysui::hint_bar(p, "", "", "", "");
      break;
    case Phase::Join:
      sysui::top_bar(p, "Wi-Fi");
      snprintf(buf, sizeof buf, "Joining %s...", g_target);
      draw_centered_note(p, buf, "This can take up to 15 seconds.");
      sysui::hint_bar(p, "", "", "", "");
      break;
    case Phase::Forget:
      sysui::top_bar(p, "Wi-Fi");
      snprintf(buf, sizeof buf, "Forget %s?", g_target);
      draw_centered_note(p, buf, "The saved password is removed from this device.");
      sysui::hint_bar(p, "cancel", "forget", "", "");
      break;
    default: draw_list(p); break;
  }
  g_painted = true;
}

}  // namespace

bool autojoin(uint32_t timeout_ms) {
  if (hal::net::joined()) return true;
  hal::net::Ap aps[kMaxScan];
  const int n = sys::radio::scan(aps, kMaxScan);
  if (n <= 0) return false;
  sec::Wifi w;
  const int i = sec::wifi_pick(aps, n, &w);
  if (i < 0) return false;
  const bool ok = sys::radio::join(w.ssid, w.psk, timeout_ms);
  if (ok) snprintf(g_conn, sizeof g_conn, "%s", w.ssid);
  memset(&w, 0, sizeof w);
  return ok;
}

const char* connected_ssid() { return hal::net::joined() ? g_conn : ""; }

Phase phase() { return g_phase; }
int count() { return g_n; }
const char* ssid_at(int i) { return i >= 0 && i < g_n ? g_rows[i].ssid : ""; }
int rssi_at(int i) { return i >= 0 && i < g_n ? g_rows[i].rssi : 0; }
bool saved_at(int i) { return i >= 0 && i < g_n && g_rows[i].saved; }
int selected() { return g_sel; }
const char* message() { return g_msg; }
void reset() {
  g_n = g_naps = g_sel = g_top = 0;
  g_phase = Phase::Scan;
  g_painted = false;
  g_held = false;
  g_msg[0] = g_conn[0] = g_target[0] = g_psk[0] = 0;
}

}  // namespace wifi

namespace shell {
const ui::Screen wifi_screen = {wifi::enter, wifi::key, wifi::tick, wifi::draw, wifi::leave};
}  // namespace shell
}  // namespace apps
