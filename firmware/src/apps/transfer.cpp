#include "apps/transfer.h"

#include <stdio.h>
#include <string.h>

#include "apps/sysui.h"
#include "budget.h"
#include "hal/clock.h"
#include "gfx/digits.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "apps/wifi.h"
#include "sys/radio.h"
#include "sys/transfer_http.h"
#include "input/keys.h"

namespace apps {

Transfer::Action Transfer::key(input::Key k, bool held) {
  if (held && input::press_on_down(k)) return Action::Stay;  // the arrow already moved on key-down
  switch (k) {
    case input::Key::Prev:
    case input::Key::Left: sel_ = (sel_ + COUNT - 1) % COUNT; break;
    case input::Key::Next:
    case input::Key::Right: sel_ = (sel_ + 1) % COUNT; break;
    case input::Key::Back: return Action::Back;
    case input::Key::Ok: return sel_ == 0 ? Action::OpenUsbDrive : Action::OpenWifi;
    default: break;
  }
  return Action::Stay;
}

// Chrome frame (the shell screen draws this; build() below is the flow-layout form kept for tests and fallbacks).
void draw_transfer(const Transfer& t) {
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Transfer");
  int y = ui::chrome::Painter::content_rect().y;
  sysui::Row r;
  r.two_line = true;
  r.rule = true;
  r.icon = "usb";
  r.label = "USB drive";
  r.sub = "Share the card with a computer";
  r.selected = t.selected() == 0;
  y += sysui::draw_row(p, y, r);
  r.icon = "wifi";
  r.label = "Wi-Fi transfer";
  r.sub = "Send files from a phone or computer";
  r.selected = t.selected() == 1;
  y += sysui::draw_row(p, y, r);
  sysui::hint_bar(p, "back", "open", "up", "down");
}

void Transfer::build(ui::DisplayList& dl) const {
  dl.status("Transfer");
  dl.item("USB drive", sel_ == 0);
  dl.item("Wi-Fi transfer", sel_ == 1);
  dl.footer("Prev/Next move    Ok open    Back home");
}

// ---- Wi-Fi transfer ----

void WifiTransfer::enter() {
  leave();
  fail_ = "";
  if (!hal::fs::mounted()) {
    phase_ = Phase::NoCard;
    return;
  }
  const sys::radio::Status rs = sys::radio::wifi_acquire();
  if (rs != sys::radio::Status::Ok) {
    phase_ = Phase::Failed;
    fail_ = sys::radio::message(rs);
    return;
  }
  holding_ = true;
  if (!hal::net::joined() && !apps::wifi::autojoin()) {
    leave();
    phase_ = Phase::NoWifi;
    return;
  }
  logic_.begin(sys::transfer_http::random32());
  if (!sys::transfer_http::start(&logic_)) {
    leave();
    phase_ = Phase::Failed;
    fail_ = "Could not start the server";
    return;
  }
  phase_ = Phase::Active;
  note_activity();
  seen_sent_ = logic_.files_sent();
  seen_fails_ = logic_.failures();
  seen_up_ = logic_.upload_active();
  seen_req_ = sys::transfer_http::requests();
  shown_sent_ = 0;
  shown_locked_ = false;
}

void WifiTransfer::leave() {
  if (sys::transfer_http::running()) sys::transfer_http::stop();
  logic_.upload_abort();
  if (holding_) {
    sys::radio::wifi_release();
    holding_ = false;
  }
}

WifiTransfer::Action WifiTransfer::key(input::Key k, bool) {
  return k == input::Key::Back ? Action::Close : Action::Stay;
}

void WifiTransfer::note_activity() { last_activity_ms_ = hal::clock::millis(); }

void WifiTransfer::tick() {
  if (phase_ != Phase::Active) return;
  sys::transfer_http::poll();
  // ponytail: requests are inferred from Logic state changes until the HTTP glue calls note_activity(), upgrade path: a
  // request counter in sys::transfer_http.
  const uint32_t req = sys::transfer_http::requests();
  if (req != seen_req_) {
    seen_req_ = req;
    note_activity();
  }
  if (logic_.files_sent() != seen_sent_ || logic_.failures() != seen_fails_ || logic_.upload_active() || seen_up_) {
    seen_sent_ = logic_.files_sent();
    seen_fails_ = logic_.failures();
    seen_up_ = logic_.upload_active();
    note_activity();
  }
  if (hal::clock::millis() - last_activity_ms_ >= budget::TRANSFER_IDLE_STOP_MS) {
    leave();  // server stopped, radio released: the device may sleep
    phase_ = Phase::Idle;
  }
}

bool WifiTransfer::dirty() {
  if (phase_ != Phase::Active) return false;
  if (logic_.files_sent() == shown_sent_ && logic_.locked() == shown_locked_) return false;
  shown_sent_ = logic_.files_sent();
  shown_locked_ = logic_.locked();
  return true;
}

void WifiTransfer::status_text(char* out, size_t cap) const {
  if (logic_.locked()) snprintf(out, cap, "LOCKED  wrong PIN x%d", sys::transfer::MAX_FAILURES);
  else if (logic_.files_sent() == 0) snprintf(out, cap, "DRIVE  waiting");
  else snprintf(out, cap, "%d %s sent", logic_.files_sent(), logic_.files_sent() == 1 ? "file" : "files");
}

void draw_wifitransfer(const WifiTransfer& w) {
  using ui::chrome::Font;
  namespace L = ui::layout;
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Wi-Fi transfer");
  if (w.phase() != WifiTransfer::Phase::Active) {
    const char* icon = "wifi";
    const char* heading = "";
    const char* l1 = "";
    const char* l2 = "";
    switch (w.phase()) {
      case WifiTransfer::Phase::NoCard:
        heading = "No SD card";
        l1 = "Insert the card to send files.";
        break;
      case WifiTransfer::Phase::NoWifi:
        heading = "Not connected to Wi-Fi";
        l1 = "Connect in Wi-Fi on the Home screen,";
        l2 = "then open this again.";
        break;
      case WifiTransfer::Phase::Idle:
        heading = "Transfer stopped";
        l1 = "stopped after 10 min idle";
        l2 = "Open Wi-Fi transfer again to restart.";
        break;
      default:
        heading = "Could not start";
        l1 = w.failure();
        break;
    }
    sysui::draw_note(p, ui::chrome::Painter::content_rect(), icon, heading, l1, l2);
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect(true);
  const int axis = L::SCREEN_W / 2;
  int y = c.y + L::PIN_TOP;
  p.text_centered(axis, y, "PIN", Font::BodyBold);
  y += p.line_h(Font::BodyBold) + L::PIN_LABEL_GAP;
  const int dw = gfx::digits::width(w.pin(), L::PIN_DIGIT_SCALE);
  gfx::digits::draw(p.target(), L::center_x(dw), y, L::PIN_DIGIT_SCALE, w.pin());
  ui::chrome::rec::emit_text(ui::chrome::rec::Align::Center, axis,
                             ui::chrome::rec::Box{L::center_x(dw), y, dw, gfx::digits::height(L::PIN_DIGIT_SCALE), true},
                             "PIN digits");
  y += gfx::digits::height(L::PIN_DIGIT_SCALE) + L::PIN_BELOW;
  const char* l0 = "Open this on a phone or computer on the same Wi-Fi:";
  y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, l0, Font::Body, true) + L::PIN_INFO_GAP;
  p.text_centered(axis, y, "shipwright.local", Font::LargeBold);
  y += p.line_h(Font::LargeBold) + L::PIN_URL_GAP;
  char ip[24];
  sys::transfer_http::local_ip(ip, sizeof ip);
  if (ip[0]) {
    char line[48];
    snprintf(line, sizeof line, "or http://%s", ip);
    p.text_centered(axis, y, line, Font::Body);
  }
  char st[40];
  w.status_text(st, sizeof st);
  p.status_line(st);
  sysui::hint_bar(p, "stop", "", "", "");
}

}  // namespace apps
