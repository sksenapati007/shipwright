#include "sys/tilt.h"

#include <math.h>

#include "hal/clock.h"
#include "hal/imu.h"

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
  if (!hal::imu::present()) return false;
  if (!g_running) {
    if (!hal::imu::start(25)) return false;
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
  if (g != Gesture::None) {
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
