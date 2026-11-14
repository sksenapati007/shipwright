#include "sys/tilt.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>

#include "hal/clock.h"
#include "hal/imu.h"
#include "sys/log.h"

namespace sys::tilt {

namespace {
constexpr float kRad2Deg = 57.29577951f;
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
float shape(float d, const Config& c) {
  const float a = fabsf(d);
  if (a <= c.dead_deg) return 0.0f;
  const float v = clampf((a - c.dead_deg) / (c.full_deg - c.dead_deg), 0.0f, 1.0f);
  return d < 0 ? -v : v;
}
float wrap180(float d) {
  while (d > 180.0f) d -= 360.0f;
  while (d < -180.0f) d += 360.0f;
  return d;
}
}  // namespace

Detector::Detector(const Config& c) : cfg_(c) {}

void Detector::reset() {
  init_ = false;
  armed_ = true;
  over_ = 0;
  x_ = y_ = 0;
  fired_once_ = false;
}

Gesture Detector::feed(float ax, float ay, float az, uint32_t ms) {
  const float mag = sqrtf(ax * ax + ay * ay + az * az);
  if (mag < 0.6f || mag > 1.5f) return Gesture::None;  // shaking or free fall: gravity is not readable, keep state
  const float lat = asinf(clampf(ax / mag, -1.0f, 1.0f)) * kRad2Deg * cfg_.lateral_sign;
  const float pit = atan2f(ay, az) * kRad2Deg * cfg_.pitch_sign;
  if (!init_) {
    init_ = true;
    rest_lat_ = s_lat_ = anchor_ = lat;
    rest_pit_ = s_pit_ = pit;
    anchor_ms_ = last_ms_ = band_ms_ = ms;
    x_ = y_ = 0;
    return Gesture::None;
  }
  const uint32_t dt = ms - last_ms_;
  last_ms_ = ms;
  s_lat_ += cfg_.alpha * (lat - s_lat_);
  s_pit_ += cfg_.alpha * wrap180(pit - s_pit_);

  const float d = s_lat_ - rest_lat_;
  const float ad = fabsf(d);
  x_ = shape(d, cfg_);
  y_ = shape(wrap180(s_pit_ - rest_pit_), cfg_);

  if (ad <= cfg_.rearm_deg) {
    armed_ = true;
    over_ = 0;
    anchor_ = s_lat_;
    anchor_ms_ = band_ms_ = ms;
    if (cfg_.auto_rest) {  // slow posture drift near rest: follow it (time constant 5 s)
      const float k = dt >= 5000 ? 1.0f : (float)dt / 5000.0f;
      rest_lat_ += k * d;
      rest_pit_ += k * wrap180(s_pit_ - rest_pit_);
    }
  } else if (cfg_.auto_rest && (armed_ || ad < cfg_.threshold_deg)) {  // a steady new pose outside the band becomes the
    // rest pose. After a fire only a pose below the threshold counts: the return to the old rest is then less than the
    // threshold away and cannot fire the opposite gesture; a held full tilt stays disarmed.
    if (fabsf(s_lat_ - anchor_) < 3.0f) {
      if (ms - anchor_ms_ >= cfg_.recapture_ms) {
        rest_lat_ = s_lat_;
        rest_pit_ = s_pit_;
        armed_ = true;
        over_ = 0;
        anchor_ms_ = ms;
        return Gesture::None;
      }
    } else {
      anchor_ = s_lat_;
      anchor_ms_ = ms;
    }
  }

  if (!armed_ || (fired_once_ && ms - last_fire_ms_ < cfg_.cooldown_ms)) {
    over_ = 0;
    return Gesture::None;
  }
  if (ad >= cfg_.threshold_deg) {
    if (ms - band_ms_ > cfg_.max_gesture_ms) {  // a slow lean (posture change) is not a gesture
      over_ = 0;
      return Gesture::None;
    }
    if (++over_ >= 2) {  // two consecutive filtered samples: a spike never fires
      over_ = 0;
      armed_ = false;
      fired_once_ = true;
      last_fire_ms_ = ms;
      return d > 0 ? Gesture::Next : Gesture::Prev;
    }
  } else {
    over_ = 0;
  }
  return Gesture::None;
}

namespace service {
namespace {
constexpr uint32_t kPeriodMs = 40;  // ~25 Hz
Detector g_det;
bool g_held[(int)Holder::kCount] = {};
bool g_running = false;
uint32_t g_last = 0;
Gesture g_pending = Gesture::None;
uint32_t g_activity = 0;
float g_ax = 0, g_ay = 0;

// Live tilt log for on-device tuning (serial only, never the card: it runs once a second while tilt is held).
void live(const char* fmt, ...) {
  if (!sys::log_sink()) return;
  char b[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  sys::log_sink()(b);
}
uint32_t g_live_ms = 0;
Stats g_stats;

void apply_mode() {
  Config c = g_det.config();
  c.auto_rest = !g_held[(int)Holder::Ship];  // games need a steady held tilt to stay put
  g_det.set_config(c);
}
void stop_if_idle() {
  if (g_running && !active()) {
    hal::imu::stop();
    g_running = false;
    g_pending = Gesture::None;
  }
}
}  // namespace

bool available() { return hal::imu::present(); }

bool hold(Holder h) {
  static uint32_t s_fail_ms = 0;  // the reader retries every loop pass: one failure line per 5 s
  const bool say = hal::clock::millis() - s_fail_ms >= 5000;
  if (!hal::imu::present()) {
    g_stats.state = -1;
    if (say) {
      s_fail_ms = hal::clock::millis();
      live("tilt: hold %d: no IMU (begin failed or WHO_AM_I mismatch)", (int)h);
      SW_LOG("tilt: hold %d: no IMU", (int)h);
    }
    return false;
  }
  if (!g_running) {
    if (!hal::imu::start(25)) {
      g_stats.state = -2;
      if (say) {
        s_fail_ms = hal::clock::millis();
        live("tilt: hold %d: IMU wake failed", (int)h);
        SW_LOG("tilt: hold %d: IMU wake failed", (int)h);
      }
      return false;
    }
    live("tilt: hold %d: IMU awake", (int)h);
    SW_LOG("tilt: hold %d: IMU awake", (int)h);
    g_stats.state = 1;
    g_running = true;
    g_det.reset();
    g_pending = Gesture::None;
    g_last = hal::clock::millis() - kPeriodMs;
  }
  g_held[(int)h] = true;
  apply_mode();
  return true;
}

void release(Holder h) {
  g_held[(int)h] = false;
  apply_mode();
  stop_if_idle();
}

bool held(Holder h) { return g_held[(int)h]; }

bool active() {
  for (bool b : g_held)
    if (b) return true;
  return false;
}

void tick() {
  if (!g_running) return;
  const uint32_t now = hal::clock::millis();
  if (now - g_last < kPeriodMs) return;
  g_last = now;
  float ax, ay, az;
  if (!hal::imu::read(ax, ay, az)) return;
  const Gesture g = g_det.feed(ax, ay, az, now);
  if (now - g_live_ms >= 1000) {
    g_live_ms = now;
    const float mag = sqrtf(ax * ax + ay * ay + az * az);
    live("tilt: a=(%.2f %.2f %.2f) |a|=%.2f roll(x)=%.0f pitch=%.0f roll(y)=%.0f x=%.2f", ax, ay, az, mag,
         mag > 0 ? asinf(fmaxf(-1.f, fminf(1.f, ax / mag))) * 57.2958f : 0.f, atan2f(ay, az) * 57.2958f,
         mag > 0 ? asinf(fmaxf(-1.f, fminf(1.f, ay / mag))) * 57.2958f : 0.f, g_det.x());
  }
  {  // peak lateral angle of each excursion past 8 deg (tuning log)
    static float s_peak = 0.f;
    const float mag = sqrtf(ax * ax + ay * ay + az * az);
    const float lat = mag > 0 ? asinf(fmaxf(-1.f, fminf(1.f, ax / mag))) * 57.2958f : 0.f;
    g_stats.lateral = lat;
    g_stats.from_rest = g_det.lateral_deg();
    if (fabsf(lat) > 8.f) {
      if (fabsf(lat) > fabsf(s_peak)) s_peak = lat;
    } else if (s_peak != 0.f) {
      live("tilt: excursion peak %.0f deg", s_peak);
      SW_LOG("tilt: excursion peak %.0f deg", s_peak);
      g_stats.last_peak = s_peak;
      s_peak = 0.f;
    }
  }
  if (g != Gesture::None) {
    live("tilt: gesture %s", g == Gesture::Next ? "next" : "prev");
    SW_LOG("tilt: gesture %s", g == Gesture::Next ? "next" : "prev");
    if (g == Gesture::Next) g_stats.next++;
    else g_stats.prev++;
    g_pending = g;
    g_activity++;
  }
  if (g_held[(int)Holder::Ship]) {  // a steered game: a changing tilt is the player's input; raw sampling is not
    if (fabsf(g_det.x() - g_ax) >= 0.1f || fabsf(g_det.y() - g_ay) >= 0.1f) {
      g_ax = g_det.x();
      g_ay = g_det.y();
      g_activity++;
    }
  }
}
uint32_t activity_seq() { return g_activity; }
Stats stats() { return g_stats; }

Gesture take_gesture() {
  const Gesture g = g_pending;
  g_pending = Gesture::None;
  return g;
}

float x() { return g_running ? g_det.x() : 0.0f; }
float y() { return g_running ? g_det.y() : 0.0f; }
void recenter() { g_det.recenter(); }
Detector& detector() { return g_det; }

void shutdown() {
  for (bool& b : g_held) b = false;
  stop_if_idle();
  hal::imu::stop();  // also when the flag state was lost
  g_running = false;
}

void reset_for_test() {
  for (bool& b : g_held) b = false;
  g_running = false;
  g_pending = Gesture::None;
  g_det = Detector();
  g_activity = 0;
  g_ax = g_ay = 0;
}
}  // namespace service
}  // namespace sys::tilt
