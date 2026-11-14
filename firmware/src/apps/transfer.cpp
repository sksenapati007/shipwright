#include "apps/transfer.h"

#include <stdio.h>
#include <string.h>

#include "apps/sysui.h"
#include "gfx/digits.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/net.h"
#include "apps/wifi.h"
#include "sys/radio.h"
#include "sys/transfer_http.h"

namespace apps {

Transfer::Action Transfer::key(input::Key k, bool) {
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

void WifiTransfer::tick() {
  if (phase_ == Phase::Active) sys::transfer_http::poll();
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
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Wi-Fi transfer");
  const int x = ui::chrome::MARGIN, cw = gfx::W - 2 * ui::chrome::MARGIN;
  if (w.phase() != WifiTransfer::Phase::Active) {
    const ui::chrome::Rect c = ui::chrome::Painter::content_rect();
    int y = c.y + 28;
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
        l1 = "Connect to your network in";
        l2 = "Settings, then open this again.";
        break;
      default:
        heading = "Could not start";
        l1 = w.failure();
        break;
    }
    sysui::draw_icon_ink(p.target(), x, y, "wifi", false, 2);
    y += gfx::ICON_PX_2X + 20;
    y = sysui::draw_para(p, x, y, cw, heading, Font::LargeBold) + 10;
    if (l1[0]) y = sysui::draw_para(p, x, y, cw, l1, Font::Body) + 6;
    if (l2[0]) y = sysui::draw_para(p, x, y, cw, l2, Font::Body) + 6;
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect(true);
  int y = c.y + 22;
  const char* lbl = "PIN";
  p.text((gfx::W - p.text_width(lbl, Font::BodyBold)) / 2, y, lbl, Font::BodyBold);
  y += p.line_h(Font::BodyBold) + 10;
  constexpr int kScale = 14;  // 4 digits: 23 cells wide, 98 px tall
  const int dw = gfx::digits::width(w.pin(), kScale);
  gfx::digits::draw(p.target(), (gfx::W - dw) / 2, y, kScale, w.pin());
  y += gfx::digits::height(kScale) + 34;
  const char* l0 = "Open this on a phone or computer on the same Wi-Fi:";
  y = sysui::draw_para(p, x, y, cw, l0, Font::Body) + 12;
  const char* url = "shipwright.local";
  p.text((gfx::W - p.text_width(url, Font::LargeBold)) / 2, y, url, Font::LargeBold);
  y += p.line_h(Font::LargeBold) + 14;
  char ip[24];
  sys::transfer_http::local_ip(ip, sizeof ip);
  if (ip[0]) {
    char line[48];
    snprintf(line, sizeof line, "or http://%s", ip);
    p.text((gfx::W - p.text_width(line, Font::Body)) / 2, y, line, Font::Body);
  }
  char st[40];
  w.status_text(st, sizeof st);
  p.status_line(st);
  sysui::hint_bar(p, "stop", "", "", "");
}

}  // namespace apps
