// Host display: two in-memory 48,000 byte buffers (native 800x480, MSB first, 1 = white); records every call.
#include <string.h>

#include <deque>

#include "hal/display_seed.h"
#include "hal/host/display_seed_hooks.h"
#include "hal/host/hooks.h"

namespace {
constexpr int kW = 800, kH = 480, kRow = kW / 8, kSize = kRow * kH;
uint8_t g_fb[kSize], g_prev[kSize];
bool g_init = false, g_asleep = true, g_fault = false;
int g_seeds = 0;
uint8_t g_seeded[kSize];
hal::display::Ctl g_ctl = hal::display::Ctl::SSD1677;
uint8_t g_ver = 0;
std::vector<hal::host::DisplayCall> g_calls;
struct Scripted {
  uint32_t busy;
  bool ok;
};
std::deque<Scripted> g_script;

void ensure() {
  if (g_init) return;
  memset(g_fb, 0xFF, kSize);
  memset(g_prev, 0xFF, kSize);
  g_init = true;
}

uint32_t default_busy(hal::display::Mode m) {
  switch (m) {
    case hal::display::Mode::Deep: return 3500;
    case hal::display::Mode::Clean: return 1500;
    case hal::display::Mode::FastSafe: return 600;
    default: return 300;
  }
}
Scripted next_result(uint32_t dflt) {
  if (g_script.empty()) return {dflt, true};
  Scripted s = g_script.front();
  g_script.pop_front();
  return s;
}
}  // namespace

namespace hal::host {
void display_reset() {
  g_init = false;
  g_asleep = true;
  g_fault = false;
  g_seeds = 0;
  g_ctl = display::Ctl::SSD1677;
  g_ver = 0;
  g_calls.clear();
  g_script.clear();
}
const std::vector<DisplayCall>& display_calls() { return g_calls; }
void display_clear_calls() { g_calls.clear(); }
void display_set_controller(display::Ctl ctl, uint8_t ver_id) {
  g_ctl = ctl;
  g_ver = ver_id;
}
void display_script_busy(uint32_t busy_ms, bool ok) { g_script.push_back({busy_ms, ok}); }
void display_set_fault_latched(bool v) { g_fault = v; }
bool display_is_asleep() { return g_asleep; }
int display_seed_calls() { return g_seeds; }
const uint8_t* display_seeded_frame() { return g_seeds ? g_seeded : nullptr; }
}  // namespace hal::host

namespace hal::display {
bool begin(bool) {
  ensure();
  g_asleep = false;
  g_calls.push_back({hal::host::DisplayCall::Begin, Mode::Deep, 0, 0, 0, 0, 0, true});
  return true;
}
Info info() { return {g_ctl, g_ver, true}; }
uint8_t* fb() {
  ensure();
  return g_fb;
}
const uint8_t* prev() {
  ensure();
  return g_prev;
}
bool show(Mode m, uint32_t* busy_ms) {
  ensure();
  Scripted r = next_result(default_busy(m));
  if (busy_ms) *busy_ms = r.busy;
  g_calls.push_back({hal::host::DisplayCall::Show, m, 0, 0, kW, kH, r.busy, r.ok});
  g_asleep = false;  // show() re-inits seamlessly after sleep()
  if (!r.ok) return false;
  memcpy(g_prev, g_fb, kSize);
  return true;
}
bool show_window(int x, int y, int w, int h, uint32_t* busy_ms) {
  ensure();
  if (w <= 0 || h <= 0 || x < 0 || y < 0 || (x & 7) || (w & 7) || x + w > kW || y + h > kH) return false;
  Scripted r = next_result(default_busy(Mode::Fast));
  if (busy_ms) *busy_ms = r.busy;
  g_calls.push_back({hal::host::DisplayCall::ShowWindow, Mode::Fast, x, y, w, h, r.busy, r.ok});
  g_asleep = false;
  if (!r.ok) return false;
  for (int row = y; row < y + h; row++) memcpy(g_prev + row * kRow + x / 8, g_fb + row * kRow + x / 8, (size_t)(w / 8));
  return true;
}
void sleep() {
  g_asleep = true;
  g_calls.push_back({hal::host::DisplayCall::Sleep, Mode::Deep, 0, 0, 0, 0, 0, true});
}
bool apply_tuning(const uint8_t* blob, size_t n) {
  // S6: only the SSD1677 accepts a blob, and only a 112-byte one. display::lut_check does the real validation.
  bool ok = blob != nullptr && n == 112 && g_ctl == Ctl::SSD1677;
  g_calls.push_back({hal::host::DisplayCall::Tuning, Mode::Fast, 0, 0, 0, 0, 0, ok});
  return ok;
}
bool seed_baseline() {
  ensure();
  memcpy(g_prev, g_fb, kSize);
  memcpy(g_seeded, g_fb, kSize);
  g_seeds++;
  return true;
}
bool fault_latched() { return g_fault; }
}  // namespace hal::display
