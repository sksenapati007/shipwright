// Tilt input (phase 9.3). Two layers:
//  - Detector: pure logic, no HAL. Fed with accelerometer samples (g) and a millisecond clock, it outputs a discrete
//    page-turn gesture (TiltNext / TiltPrev) and a continuous signed tilt per axis (-1..1, dead zone) for games.
//    The lateral angle is the roll about the device's long axis (asin(ax/|a|)), so tilting the screen's top towards or
//    away from the reader (pitch) does not turn pages. Angles are measured from the rest pose captured when the
//    detector starts (or recenter()).
//  - service: owns the IMU power. The IMU sleeps unless a holder (reader option or a ship) holds it; sampling runs at
//    ~25 Hz from tick() (main loop) only while held.
#pragma once
#include <stdint.h>

namespace sys::tilt {

enum class Gesture : uint8_t { None, Next, Prev };

struct Config {
  float threshold_deg = 18.0f;  // session 1: real tilts measured 17-22 deg; was 27  // lateral tilt from rest that fires a gesture
  float rearm_deg = 8.0f;       // must come back within this of rest before the next gesture (hysteresis)
  uint32_t cooldown_ms = 600;   // minimum gap between two gestures
  uint32_t recapture_ms = 3000; // a pose held this long outside the rearm band becomes the new rest (auto_rest only)
  float dead_deg = 6.0f;        // continuous value: zero inside this
  float full_deg = 30.0f;       // continuous value: +-1 at and beyond this
  float lateral_sign = 1.0f;    // +1: positive lateral angle = Next. Flip per board mount (on-device calibration)
  float pitch_sign = 1.0f;
  uint32_t max_gesture_ms = 900; // rearm band to threshold within this, or it is a slow lean and does not fire
  float alpha = 0.4f;           // low-pass weight of a new sample (about 25 Hz input)
  bool auto_rest = true;        // follow slow posture changes; the service turns it off while a ship holds the IMU
};

class Detector {
 public:
  explicit Detector(const Config& c = Config());
  void set_config(const Config& c) { cfg_ = c; }
  const Config& config() const { return cfg_; }
  void reset();       // forget the rest pose: the next sample becomes it
  void recenter() { reset(); }
  Gesture feed(float ax, float ay, float az, uint32_t ms);
  float x() const { return x_; }  // continuous lateral, -1..1 (positive = Next side)
  float y() const { return y_; }  // continuous pitch, -1..1
  float lateral_deg() const { return init_ ? s_lat_ - rest_lat_ : 0.0f; }  // smoothed, from rest
  float pitch_deg() const { return init_ ? s_pit_ - rest_pit_ : 0.0f; }
  float rest_lateral_deg() const { return rest_lat_; }
  bool armed() const { return armed_; }

 private:
  Config cfg_;
  bool init_ = false, armed_ = true;
  float rest_lat_ = 0, rest_pit_ = 0, s_lat_ = 0, s_pit_ = 0, anchor_ = 0;
  uint32_t last_ms_ = 0, last_fire_ms_ = 0, anchor_ms_ = 0, band_ms_ = 0;
  bool fired_once_ = false;
  uint8_t over_ = 0;
  float x_ = 0, y_ = 0;
};

namespace service {
enum class Holder : uint8_t { Reader, Ship, Diag, kCount };  // Diag: Diagnostics > Tilt test page
// Tuning numbers for the Diagnostics > Tilt test page (session 1: the USB cable is a pogo connector, so the test
// must be readable on the device). Raw sideways angle from level, the peak of the last excursion past 8 deg, the
// gesture counts since boot, and the last hold result.
struct Stats {
  float lateral = 0.f;      // raw sideways angle, degrees (from level, not from rest)
  float from_rest = 0.f;    // detector's smoothed angle from its rest pose
  float last_peak = 0.f;    // peak of the last finished excursion
  uint32_t next = 0, prev = 0;
  int state = 0;            // 0 never held, 1 awake, -1 no IMU, -2 wake failed
};
Stats stats();
bool available();                // IMU present on this board
bool hold(Holder h);             // wake the IMU for this holder; false (and inert) when absent. Idempotent.
void release(Holder h);          // last release puts the IMU back to sleep
bool held(Holder h);
bool active();                   // any holder
void tick();                     // main loop: sample at ~25 Hz while held; cheap no-op otherwise
uint32_t activity_seq();         // grows on each gesture and on a changing steered tilt (idle clock); raw samples never count
Gesture take_gesture();          // most recent undelivered gesture, then None
float x();                       // continuous values (0 when not active)
float y();
void recenter();                 // new rest pose from the next sample
Detector& detector();            // for the calibration log / tests
void shutdown();                 // release everything and sleep the IMU: call on idle sleep and before deep sleep
void reset_for_test();
}  // namespace service

}  // namespace sys::tilt
