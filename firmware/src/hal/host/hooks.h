// Test / simulator hooks for the host HAL implementations. Host only; never included from portable code.
// Every host HAL keeps its state in this directory's .cpp files; reset_all() returns all of it to defaults
// (files on disk are left alone).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

#include "hal/ble.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/input.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "hal/ota.h"
#include "hal/power.h"
#include "hal/usb.h"

namespace hal::host {

void reset_all();
void advance_ms(uint32_t ms);  // virtual time: hal::clock::millis() and now() move only through this

// ---- display: records every call; busy times and results are scriptable ----
struct DisplayCall {
  enum Kind { Begin, Show, ShowWindow, Sleep, Tuning } kind;
  display::Mode mode;  // Show only
  int x, y, w, h;      // ShowWindow only
  uint32_t busy_ms;
  bool ok;
};
const std::vector<DisplayCall>& display_calls();
void display_clear_calls();
void display_set_controller(display::Ctl ctl, uint8_t ver_id);
void display_script_busy(uint32_t busy_ms, bool ok = true);  // queued: result of the next show()/show_window()
void display_set_fault_latched(bool v);
bool display_is_asleep();

// ---- input: scripted queue of pressed masks; each entry is returned for `polls` calls of raw() ----
void input_push(uint8_t mask, int polls = 1);
void input_clear();
// Samples the device would have taken during a refresh (hal/input_queue.h), returned by take_sample() in order.
void input_sample_push(uint8_t mask, uint32_t ms);
int input_sample_starts();  // sample_start() calls so far (input_reset clears)

// ---- power ----
void power_set_battery(const power::Batt& b);
void power_set_usb_host(bool v);
void power_set_wake_reason(int r);
void power_set_heap(uint32_t free_bytes, uint32_t largest);
void power_set_psram_total(uint32_t bytes);
uint32_t power_idle_total_ms();
uint32_t power_light_sleep_total_ms();
int power_light_sleep_count();
void net_set_wifi_on_ok(bool);
int power_restart_count();
// Called at the start of host deep_sleep() (which is noreturn); a test hook may longjmp out. nullptr clears.
void power_set_deep_sleep_hook(void (*fn)());

// ---- clock ----
void clock_set_rtc_ok(bool v);

// ---- fs: stdio rooted at a directory (`--sd <dir>`) ----
void fs_set_root(const char* dir);  // nullptr = no card

// ---- kv: JSON file with a configurable entry limit ----
void kv_set_file(const char* path);  // nullptr = memory only; loads the file if it exists
void kv_set_limit(int entries);
void kv_reload();                    // drop memory state, re-read the file

// ---- net: fixtures.json maps URL to {status, file}; file is relative to fixtures.json ----
bool net_load_fixtures(const char* json_path);
int net_popen_count();               // curl processes started since net_reset (tests)
void net_set_live(bool v);           // unknown URLs shell out to curl instead of "offline"
void net_set_aps(const std::vector<net::Ap>& aps);
void net_set_join_result(bool ok);
// The simulator CLI (fixtures or --live) has no saved network to auto-join: report the link as already up.
void net_assume_joined(bool v);
void net_set_ntp_time(int64_t unix);  // 0 = ntp() fails
struct NetCall {
  std::string method, url;
  std::vector<std::string> hdrs;  // Req.hdr[] entries actually sent on this hop (credentials dropped cross-host)
};
const std::vector<NetCall>& net_calls();
// Called at the first sign of network work (wifi_on() or an http() request), before it is served; nullptr = none.
void net_set_activity_hook(void (*fn)());
// http() return values on host: HTTP status, or -1 offline / unknown URL, -2 aborted by sink, -3 over max_bytes.

// ---- ble: length-prefixed (2 byte big endian) frames over a pair of streams ----
void ble_set_streams(FILE* in, FILE* out);  // nullptr = in-memory only
void ble_set_connected(bool up);            // fires the conn callback
void ble_inject(const uint8_t* p, size_t n);  // deliver a frame to the rx callback
bool ble_pump();                            // read one frame from the input stream; false on EOF
const std::vector<std::vector<uint8_t>>& ble_sent();
void ble_set_mtu(int mtu);

// ---- ota: <dir>/app0.bin, app1.bin and otadata.bin (two 4 KiB sectors) ----
void ota_set_dir(const char* dir);
void ota_set_running(int bank);
void ota_fail_next_otadata_readback(bool v);  // next otadata_write reports a readback mismatch
bool ota_marked_valid();

// ---- imu: constant scripted acceleration in g; read() answers only while the sensor is awake (hal/imu.h) ----
void imu_set_present(bool v);
void imu_set_accel(float ax, float ay, float az);
bool imu_is_awake();
int imu_start_count();  // wake transitions since reset
int imu_stop_count();   // sleep transitions since reset

// ---- usb ----
void usb_set_state(usb::Msc s);
void usb_set_host_suspended(bool v);

}  // namespace hal::host
