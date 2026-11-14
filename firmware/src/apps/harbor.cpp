#include "apps/harbor.h"

#include <atomic>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apps/shell.h"
#include "apps/sysui.h"
#include "budget.h"
#include "gfx/digits.h"
#include "hal/ble.h"
#include "hal/ble_id.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "sync/server.h"
#include "sys/radio.h"
#include "sys/safemode.h"
#include "sys/settings.h"
#include "sys/transfer_http.h"

namespace apps {
namespace {

// ---- state shared with the BLE stack's context: atomics and one SPSC ring, nothing else ----
std::atomic<bool> g_up{false};
std::atomic<uint32_t> g_edges{0};
std::atomic<bool> g_overflow{false};
uint8_t* g_ring = nullptr;
std::atomic<size_t> g_head{0}, g_tail{0};  // monotonic byte counters; slot = counter % kRingBytes
hsync::Server* g_srv = nullptr;
int g_last_mtu = 0;

constexpr size_t kRing = Harbor::kRingBytes;
constexpr int PASS_SCALE = 12;  // ponytail: 6 digits at scale 12 are 420 px wide; the layout grid has no passkey scale, upgrade path: ui/layout.h PASS_DIGIT_SCALE

void ring_put(const uint8_t* p, size_t n, size_t pos) {
  const size_t k = pos % kRing;
  const size_t first = n < kRing - k ? n : kRing - k;
  memcpy(g_ring + k, p, first);
  if (first < n) memcpy(g_ring, p + first, n - first);
}
void ring_get(uint8_t* p, size_t n, size_t pos) {
  const size_t k = pos % kRing;
  const size_t first = n < kRing - k ? n : kRing - k;
  memcpy(p, g_ring + k, first);
  if (first < n) memcpy(p + first, g_ring, n - first);
}

// BLE context: write values arrive here. Quick, no card access, no Server.
void rx_cb(const uint8_t* p, size_t n) {
  if (!g_ring || n == 0 || n > 0xFFFF) return;
  const size_t h = g_head.load(std::memory_order_relaxed);
  const size_t t = g_tail.load(std::memory_order_acquire);
  if (kRing - (h - t) < n + 2) {
    g_overflow.store(true, std::memory_order_release);
    return;
  }
  const uint8_t len[2] = {(uint8_t)n, (uint8_t)(n >> 8)};
  ring_put(len, 2, h);
  ring_put(p, n, h + 2);
  g_head.store(h + n + 2, std::memory_order_release);
}
void conn_cb(bool up) {
  g_up.store(up, std::memory_order_release);
  g_edges.fetch_add(1, std::memory_order_acq_rel);
}

bool send_cb(void*, const uint8_t* p, size_t n) { return hal::ble::send(p, n); }

void ring_clear() {
  g_tail.store(g_head.load(std::memory_order_acquire), std::memory_order_release);
  g_overflow.store(false);
}

void free_buffers() {
  delete g_srv;
  g_srv = nullptr;
  if (g_ring) hal::power::psram_free_block(g_ring);
  g_ring = nullptr;
  g_head.store(0);
  g_tail.store(0);
}

// Radios that must stay off: safe mode, or the battery at or under the very-low line (not charging), checked on the
// live gauge as well as on the shell's hysteresis flag.
bool blocked_now() {
  if (sys::safemode::radios_blocked()) return true;
  return sys::safemode::battery_level(hal::power::battery()) == sys::safemode::Level::VeryLow;
}

void fmt_size(char* out, size_t cap, uint32_t b) {
  if (b < 1024) snprintf(out, cap, "%u B", (unsigned)b);
  else if (b < 1024 * 1024) snprintf(out, cap, "%u KB", (unsigned)(b / 1024));
  else snprintf(out, cap, "%u.%u MB", (unsigned)(b / (1024 * 1024)), (unsigned)((b % (1024 * 1024)) * 10 / (1024 * 1024)));
}

Harbor g_h;

}  // namespace

// ---- Harbor ----

bool Harbor::keep_link() const { return sys::settings::get_bool(kKeepKey); }
bool Harbor::busy() const { return holding_ && linked_; }
bool Harbor::transfer_active() const { return g_srv && g_srv->active() && (g_srv->put_active() || g_srv->get_active()); }
int Harbor::progress_pct() const {
  if (!transfer_active()) return -1;
  const uint32_t total = g_srv->progress_total();
  if (total == 0) return 0;
  const uint64_t pct = (uint64_t)g_srv->progress_done() * 100 / total;
  return pct > 100 ? 100 : (int)pct;
}

void Harbor::note_activity() { last_activity_ms_ = hal::clock::millis(); }

void Harbor::reset() {
  free_buffers();
  holding_ = linked_ = false;
  dirty_ = true;
  phase_ = Phase::NoCard;
  name_[0] = pass_[0] = last_[0] = cur_name_[0] = 0;
  fail_ = "";
  seen_bytes_ = 0;
  seen_edges_ = g_edges.load();
  last_draw_pct_ = 0xFFFFFFFF;
  seen_xfer_ = false;
  g_up.store(false);
  g_overflow.store(false);
  g_last_mtu = 0;
}

void Harbor::teardown_link() {
  if (g_srv && g_srv->active()) g_srv->end();  // a half PUT stays as .part and resumes next time
  ring_clear();
  linked_ = false;
  seen_xfer_ = false;
  cur_name_[0] = 0;
  last_draw_pct_ = 0xFFFFFFFF;
  dirty_ = true;
}

void Harbor::stop() {
  teardown_link();
  if (holding_) {
    sys::radio::ble_release();
    holding_ = false;
  }
  free_buffers();
  if (phase_ == Phase::Waiting || phase_ == Phase::Linked) phase_ = Phase::Idle;
  dirty_ = true;
}

void Harbor::enter() {
  dirty_ = true;
  if (holding_) return;  // kept link: the screen shows the live state
  fail_ = "";
  last_[0] = cur_name_[0] = 0;
  linked_ = false;
  if (!hal::fs::mounted()) {
    phase_ = Phase::NoCard;
    return;
  }
  if (blocked_now()) {
    phase_ = Phase::Blocked;
    fail_ = hsync::blocked_reason();
    if (!fail_ || !*fail_) fail_ = "Radios are off";
    return;
  }
  char mac[24];
  hal::ble::local_id(mac, sizeof mac);
  snprintf(name_, sizeof name_, "Shipwright-%c%c%c%c", mac[12], mac[13], mac[15], mac[16]);
  snprintf(pass_, sizeof pass_, "%06u", (unsigned)(sys::transfer_http::random32() % 1000000u));
  g_ring = static_cast<uint8_t*>(hal::power::psram_alloc(kRing));
  g_srv = new (std::nothrow) hsync::Server();
  if (!g_ring || !g_srv) {
    free_buffers();
    phase_ = Phase::Failed;
    fail_ = "Low memory";
    return;
  }
  g_head.store(0);
  g_tail.store(0);
  g_overflow.store(false);
  g_up.store(false);
  seen_edges_ = g_edges.load();
  const sys::radio::Status st =
      sys::radio::ble_acquire(name_, (uint32_t)strtoul(pass_, nullptr, 10), rx_cb, conn_cb);
  if (st != sys::radio::Status::Ok) {
    free_buffers();
    if (st == sys::radio::Status::Blocked) {
      phase_ = Phase::Blocked;
      fail_ = hsync::blocked_reason();
      if (!fail_ || !*fail_) fail_ = "Radios are off";
    } else {
      phase_ = Phase::Failed;
      fail_ = st == sys::radio::Status::StartFailed ? "Bluetooth did not start" : sys::radio::message(st);
    }
    return;
  }
  holding_ = true;
  phase_ = Phase::Waiting;
  g_last_mtu = 0;
  seen_bytes_ = 0;
  seen_xfer_ = false;
  note_activity();
}

void Harbor::leave() {
  if (!holding_) return;
  if (keep_link() && (phase_ == Phase::Waiting || phase_ == Phase::Linked)) return;  // BLE stays; the loop keeps serving
  stop();
}

Harbor::Action Harbor::key(input::Key k, bool) {
  if (k == input::Key::Back) return Action::Close;
  if (k == input::Key::Ok && (phase_ == Phase::Waiting || phase_ == Phase::Linked)) {
    sys::settings::set_bool(kKeepKey, !keep_link());
    sys::settings::save();
    dirty_ = true;
  }
  return Action::Stay;
}

bool Harbor::start_session() {
  hsync::Config cfg;
  cfg.send = send_cb;
  cfg.mtu = hal::ble::mtu();
  g_last_mtu = cfg.mtu;
  cfg.name = name_;
  hal::ble::local_id(id_, sizeof id_);
  cfg.id = id_;  // the Server keeps the pointer: id_ and name_ live as long as the Harbor
  if (g_srv->begin(cfg) != hsync::Start::Ok) return false;
  linked_ = true;
  phase_ = Phase::Linked;
  note_activity();
  dirty_ = true;
  return true;
}

void Harbor::tick() {
  if (!holding_) return;
  const uint32_t now = hal::clock::millis();
  // Radios forced off under us (safe mode, very low battery, USB Drive): the session is gone.
  if (!sys::radio::ble_up() || blocked_now()) {
    const bool blocked = blocked_now();
    teardown_link();
    if (sys::radio::ble_up()) sys::radio::ble_release();
    holding_ = false;
    free_buffers();
    phase_ = blocked ? Phase::Blocked : Phase::Idle;
    fail_ = blocked ? hsync::blocked_reason() : "";
    if (blocked && (!fail_ || !*fail_)) fail_ = "Radios are off";
    dirty_ = true;
    return;
  }
  const uint32_t edges = g_edges.load(std::memory_order_acquire);
  if (edges != seen_edges_) {
    seen_edges_ = edges;
    if (linked_) teardown_link();
    if (!g_up.load(std::memory_order_acquire)) phase_ = Phase::Waiting;
    if (g_up.load(std::memory_order_acquire) && !start_session()) {
      fail_ = hsync::blocked_reason();
      if (!fail_ || !*fail_) fail_ = "Radios are off";
      teardown_link();
      sys::radio::ble_release();
      holding_ = false;
      free_buffers();
      phase_ = Phase::Blocked;
      return;
    }
    dirty_ = true;
  }
  if (linked_ && g_srv) {
    const int mtu = hal::ble::mtu();
    if (mtu != g_last_mtu) {
      g_last_mtu = mtu;
      g_srv->set_mtu(mtu);
    }
    static uint8_t fr[hsync::kMtuMax + 16];
    for (;;) {
      const size_t t = g_tail.load(std::memory_order_relaxed);
      const size_t h = g_head.load(std::memory_order_acquire);
      if (t == h) break;
      uint8_t len2[2];
      ring_get(len2, 2, t);
      const size_t n = (size_t)len2[0] | ((size_t)len2[1] << 8);
      if (n <= sizeof fr) {
        ring_get(fr, n, t + 2);
        g_srv->on_rx(fr, n);
      }
      g_tail.store(t + n + 2, std::memory_order_release);
      // Watch each frame: a short transfer can begin and end inside one drain.
      if (transfer_active()) {
        seen_xfer_ = true;
        strncpy(cur_name_, g_srv->progress_name(), sizeof cur_name_ - 1);
        cur_name_[sizeof cur_name_ - 1] = 0;
      } else if (seen_xfer_) {
        seen_xfer_ = false;
        if (cur_name_[0]) strcpy(last_, cur_name_);
        cur_name_[0] = 0;
        dirty_ = true;
        last_draw_pct_ = 0xFFFFFFFF;
      }
    }
    g_srv->pump();
    if (g_overflow.load(std::memory_order_acquire)) {
      // The client ignored the window: cycle the stack, which drops the link. The half PUT resumes later.
      char name[sizeof name_], pass[sizeof pass_];
      strcpy(name, name_);
      strcpy(pass, pass_);
      teardown_link();
      sys::radio::ble_release();
      holding_ = false;
      g_up.store(false);
      if (sys::radio::ble_acquire(name, (uint32_t)strtoul(pass, nullptr, 10), rx_cb, conn_cb) == sys::radio::Status::Ok) {
        holding_ = true;
        phase_ = Phase::Waiting;
        seen_edges_ = g_edges.load();
      } else {
        free_buffers();
        phase_ = Phase::Failed;
        fail_ = "Bluetooth stopped";
      }
      dirty_ = true;
      return;
    }
    const uint32_t bytes = g_srv->bytes_in() + g_srv->bytes_out();
    if (bytes != seen_bytes_) {
      seen_bytes_ = bytes;
      note_activity();
    }
    // Transfer picture: redrawn when a transfer starts or ends (above) and when the percentage moves, at most every 3 s.
    if (transfer_active()) {
      seen_xfer_ = true;
      const uint32_t pct = (uint32_t)progress_pct();
      if (last_draw_pct_ == 0xFFFFFFFF) {
        last_draw_pct_ = pct;
        last_progress_draw_ms_ = now;
        dirty_ = true;
      } else if (pct / 5 != last_draw_pct_ / 5 && now - last_progress_draw_ms_ >= kProgressRedrawMs) {
        last_draw_pct_ = pct;
        last_progress_draw_ms_ = now;
        dirty_ = true;
      }
    }
  }
  // Idle stop: advertising or an idle link for 10 minutes releases BLE (keep-link never stops by itself).
  if (!keep_link() && now - last_activity_ms_ >= budget::TRANSFER_IDLE_STOP_MS) {
    stop();
    phase_ = Phase::Idle;
  }
}

bool Harbor::dirty() {
  const bool d = dirty_;
  dirty_ = false;
  return d;
}

void Harbor::status_text(char* out, size_t cap) const {
  char base[40];
  if (phase_ == Phase::Waiting) snprintf(base, sizeof base, "ADVERTISING  waiting");
  else if (phase_ == Phase::Linked) {
    const int pct = progress_pct();
    if (pct >= 0) snprintf(base, sizeof base, "%s  %d%%", g_srv->get_active() ? "SENDING" : "RECEIVING", pct);
    else snprintf(base, sizeof base, "LINKED  idle");
  } else base[0] = 0;
  const bool keep = (phase_ == Phase::Waiting || phase_ == Phase::Linked) && keep_link();
  snprintf(out, cap, "%s%s", base, keep ? "  keep-link on" : "");
}

void Harbor::draw() const {
  using ui::chrome::Font;
  namespace L = ui::layout;
  ui::chrome::Painter p(hal::display::fb());
  p.target().clear();
  sysui::top_bar(p, "Harbor");
  if (phase_ != Phase::Waiting && phase_ != Phase::Linked) {
    const char* heading = "";
    const char* l1 = "";
    const char* l2 = "";
    switch (phase_) {
      case Phase::NoCard:
        heading = "No SD card";
        l1 = "Insert the card to sync files.";
        break;
      case Phase::Blocked:
        heading = "Bluetooth is off";
        l1 = fail_;
        l2 = "Restart normally or charge the battery.";
        break;
      case Phase::Idle:
        heading = "Harbor stopped";
        l1 = "Stopped after 10 min with no activity.";
        l2 = "Open Harbor again to restart.";
        break;
      default:
        heading = "Could not start";
        l1 = fail_;
        break;
    }
    sysui::draw_note(p, ui::chrome::Painter::content_rect(), "anchor", heading, l1, l2);
    sysui::hint_bar(p, "back", "", "", "");
    return;
  }
  const ui::chrome::Rect c = ui::chrome::Painter::content_rect(true);
  const int axis = L::SCREEN_W / 2;
  int y = c.y + L::PIN_TOP;
  char st[56];
  status_text(st, sizeof st);
  if (phase_ == Phase::Waiting) {
    p.text_centered(axis, y, "PASSKEY", Font::BodyBold);
    y += p.line_h(Font::BodyBold) + L::PIN_LABEL_GAP;
    const int dw = gfx::digits::width(pass_, PASS_SCALE);
    gfx::digits::draw(p.target(), L::center_x(dw), y, PASS_SCALE, pass_);
    ui::chrome::rec::emit_text(ui::chrome::rec::Align::Center, axis,
                               ui::chrome::rec::Box{L::center_x(dw), y, dw, gfx::digits::height(PASS_SCALE), true},
                               "passkey digits");
    y += gfx::digits::height(PASS_SCALE) + L::PIN_BELOW;
    y = sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W, "Open Harbor on your phone or computer and choose this device:",
                         Font::Body, true) + L::PIN_INFO_GAP;
    p.text_centered(axis, y, name_, Font::LargeBold);
    y += p.line_h(Font::LargeBold) + L::PIN_URL_GAP;
    sysui::draw_para(p, L::MARGIN, y, L::CONTENT_W,
                     keep_link() ? "Keep-link is on: Bluetooth stays on after you leave this screen."
                                 : "Enter the passkey when asked. Bluetooth is on only while this screen is open.",
                     Font::Small, true);
  } else if (progress_pct() >= 0) {
    const bool sending = g_srv->get_active();
    p.text_centered(axis, y, sending ? "SENDING" : "RECEIVING", Font::BodyBold);
    y += p.line_h(Font::BodyBold) + L::PIN_LABEL_GAP;
    char fit[48];
    p.fit(g_srv->progress_name(), Font::LargeBold, L::CONTENT_W, fit, sizeof fit);
    p.text_centered(axis, y, fit, Font::LargeBold);
    y += p.line_h(Font::LargeBold) + L::PIN_BELOW;
    const int pct = progress_pct();
    char big[8];
    snprintf(big, sizeof big, "%d", pct);
    const int dw = gfx::digits::width(big, PASS_SCALE);
    gfx::digits::draw(p.target(), L::center_x(dw), y, PASS_SCALE, big);
    p.text(L::center_x(dw) + dw + 6, y + gfx::digits::height(PASS_SCALE) - p.line_h(Font::LargeBold), "%", Font::LargeBold);
    y += gfx::digits::height(PASS_SCALE) + L::PIN_BELOW;
    const int bar_h = 28;
    p.target().frame(L::MARGIN, y, L::CONTENT_W, bar_h, 2);
    const int inner = L::CONTENT_W - 8;
    p.target().fill(L::MARGIN + 4, y + 4, inner * pct / 100, bar_h - 8, gfx::Ink::Black);
    y += bar_h + L::PIN_INFO_GAP;
    char a[16], b[16], line[48];
    fmt_size(a, sizeof a, g_srv->progress_done());
    fmt_size(b, sizeof b, g_srv->progress_total());
    snprintf(line, sizeof line, "%s of %s", a, b);
    p.text_centered(axis, y, line, Font::Body);
  } else {
    p.text_centered(axis, y, "LINKED", Font::BodyBold);
    y += p.line_h(Font::BodyBold) + L::PIN_LABEL_GAP;
    p.text_centered(axis, y, "Harbor", Font::LargeBold);
    y += p.line_h(Font::LargeBold) + L::PIN_URL_GAP;
    p.text_centered(axis, y, name_, Font::Body);
    y += p.line_h(Font::Body) + L::PIN_BELOW;
    if (last_[0]) {
      char fit[48], line[64];
      p.fit(last_, Font::Body, L::CONTENT_W - 120, fit, sizeof fit);
      snprintf(line, sizeof line, "Last transfer: %s", fit);
      p.text_centered(axis, y, line, Font::Body);
    } else {
      p.text_centered(axis, y, "Ready for files, time sync and Dock installs.", Font::Small);
    }
  }
  p.status_line(st);
  sysui::hint_bar(p, keep_link() ? "hide" : "stop", keep_link() ? "keep: on" : "keep: off", "", "");
}

// ---- shell screen ----

namespace shell {
namespace {
void h_enter() {
  g_h.enter();
  mark_dirty();
}
void h_key(input::Key k, bool held) {
  if (g_h.key(k, held) == Harbor::Action::Close) pop();  // pop() runs h_leave
  else mark_dirty();
}
void h_tick() {
  g_h.tick();
  if (g_h.dirty()) mark_dirty();
}
void h_draw() { g_h.draw(); }
void h_leave() { g_h.leave(); }
}  // namespace

const ui::Screen harbor_screen = {h_enter, h_key, h_tick, h_draw, h_leave};

Harbor& harbor() { return g_h; }
bool harbor_busy() { return g_h.busy(); }
void harbor_background_tick() {
  if (g_h.holding() && stack().top() != &harbor_screen) g_h.tick();
}
void harbor_reset() { g_h.reset(); }
void harbor_stop() { g_h.stop(); }

}  // namespace shell
}  // namespace apps
