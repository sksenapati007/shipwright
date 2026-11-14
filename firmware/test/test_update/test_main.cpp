// test_update (Phase 9, task 9A): on-device update (apps/update) and the bootcommit additions.
// Host ota HAL: <tmp>/app0.bin, app1.bin, otadata.bin. Part 1 is the flow (sha256 and imagecheck abort before any bank or
// otadata write, fallback confirm, state NEW in the right sector, Boot other firmware, power loss, Dock source); part 2 is
// the screens (goldens test/golden/update_*.png; UPDATE_GOLDEN=1 rewrites them).
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "apps/update.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "hal/net.h"
#include "hal/ota.h"
#include "hal/esp32/ota_flow.h"
#include "input/keys.h"
#include "sys/bootcommit.h"
#include "sys/imagecheck.h"
#include "sys/otadata.h"
#include "sys/radio.h"
#include "sys/settings.h"
#include "version.h"

extern "C" {
#include "sha256.h"
}

namespace H = hal::host;
namespace sh = apps::shell;
using apps::Update;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;
static const uint32_t BANK = 0x640000;

static std::string sd(const char* rel) { return g_tmp + "/sd" + rel; }
static void write_file(const std::string& path, const Bytes& b) {
  for (size_t i = 1; i < path.size(); i++)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static Bytes read_file(const std::string& path, bool* ok = nullptr) {
  Bytes o;
  FILE* f = fopen(path.c_str(), "rb");
  if (ok) *ok = f != nullptr;
  if (!f) return o;
  uint8_t b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) o.insert(o.end(), b, b + n);
  fclose(f);
  return o;
}
static bool sd_has(const char* rel) {
  struct stat st;
  return stat(sd(rel).c_str(), &st) == 0;
}
static std::string sha_hex(const Bytes& d) {
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, d.data(), d.size());
  uint8_t h[32];
  sha256_final(&c, h);
  char o[65];
  for (int i = 0; i < 32; i++) snprintf(o + 2 * i, 3, "%02x", h[i]);
  return o;
}

// ---- fixture image builder (as test_boot, plus a filler so the image spans several 64 KiB chunks) ----
struct ImgOpt {
  int markers = 1;
  uint16_t chip = 9;
  bool corrupt_checksum = false;
  size_t filler = 200 * 1024;
  const char* version = "0.0.2";
};
static Bytes build_image(const ImgOpt& o = ImgOpt()) {
  Bytes seg(16, 0);  // esp_app_desc_t: magic, secure_version, reserv1[2], version[32], ...
  seg[0] = 0x32, seg[1] = 0x54, seg[2] = 0xCD, seg[3] = 0xAB;
  Bytes desc(32, 0);
  memcpy(desc.data(), o.version, strlen(o.version));
  seg.insert(seg.end(), desc.begin(), desc.end());
  for (size_t i = 0; i < o.filler; i++) seg.push_back((uint8_t)(i * 7 + 3));
  std::string tag = SHIPWRIGHT_BOARD_TAG;
  for (int m = 0; m < o.markers; m++) {
    seg.push_back('.');
    seg.insert(seg.end(), tag.begin(), tag.end());
    seg.push_back(0);
  }
  while (seg.size() % 4) seg.push_back(0);
  Bytes img(24, 0);
  img[0] = 0xE9;
  img[1] = 1;
  img[12] = (uint8_t)(o.chip & 0xFF);
  img[13] = (uint8_t)(o.chip >> 8);
  img[23] = 1;
  uint32_t load = 0x3C010020, len = (uint32_t)seg.size();
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(load >> (8 * i)));
  for (int i = 0; i < 4; i++) img.push_back((uint8_t)(len >> (8 * i)));
  img.insert(img.end(), seg.begin(), seg.end());
  uint8_t x = 0xEF;
  for (uint8_t b : seg) x ^= b;
  while ((img.size() & 15) != 15) img.push_back(0);
  img.push_back(o.corrupt_checksum ? (uint8_t)(x ^ 1) : x);
  SHA256_CTX c;
  sha256_init(&c);
  sha256_update(&c, img.data(), img.size());
  uint8_t h[32];
  sha256_final(&c, h);
  img.insert(img.end(), h, h + 32);
  return img;
}
static Bytes other_firmware() {  // a bootable image without the Shipwright marker (CrossPoint stand-in)
  ImgOpt o;
  o.markers = 0;
  o.filler = 4000;
  o.version = "crosspoint";
  return build_image(o);
}

static void put_bank(int i, const Bytes& img) { write_file(g_tmp + (i ? "/app1.bin" : "/app0.bin"), img); }
static Bytes bank_bytes(int i) { return read_file(g_tmp + (i ? "/app1.bin" : "/app0.bin")); }
static void put_otadata(uint32_t seq0, uint32_t st0, uint32_t seq1, uint32_t st1) {
  Bytes b(0x2000, 0xFF);
  if (seq0) sys::otadata::make_entry(seq0, st0, b.data());
  if (seq1) sys::otadata::make_entry(seq1, st1, b.data() + 0x1000);
  write_file(g_tmp + "/otadata.bin", b);
}
static Bytes otadata_bytes() { return read_file(g_tmp + "/otadata.bin"); }
static sys::otadata::Selection selection() {
  uint8_t s[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(s));
  return sys::otadata::current(s);
}
// Fresh device: running bank 0 (Shipwright), otadata seq 1 VALID in sector 0, bank 1 holds `other`.
static void fresh_device(const Bytes& other) {
  H::ota_set_dir(g_tmp.c_str());
  H::ota_set_running(0);
  put_bank(0, build_image());
  put_bank(1, other);
  put_otadata(1, sys::otadata::Valid, 0, 0);
}
static void put_update(const Bytes& img, bool with_sha = true, const std::string& sha_override = "") {
  write_file(sd("/update/shipwright.bin"), img);
  if (with_sha) {
    const std::string h = (sha_override.empty() ? sha_hex(img) : sha_override) + "  shipwright.bin\n";
    write_file(sd("/update/shipwright.bin.sha256"), Bytes(h.begin(), h.end()));
  }
}

void setUp() {
  H::reset_all();
  sys::radio::reset();
  sys::settings::reset();
  sh::reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/update_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  mkdir(sd("").c_str(), 0755);
  H::fs_set_root(sd("").c_str());
  hal::fs::mount();
  hal::clock::set(1794571200);
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
}
void tearDown() {
  sh::reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
  H::fs_set_root(nullptr);
}

// ---- driving the screen ----
static const ui::Screen* top() { return sh::stack().top(); }
static const Update& up() { return sh::update_state(); }
static void press(Key k, bool held = false) { top()->key(k, held); }
static void open_update() {
  sh::push(&sh::update_screen);
  TEST_ASSERT_TRUE(top() == &sh::update_screen);
}
static void pump(int max = 5000) {
  for (int i = 0; i < max && (up().phase() == Update::Phase::Working || up().phase() == Update::Phase::Fetching); i++) top()->tick();
}
static void select_row(int row) {
  while (up().selected() != row) press(Key::Next);
}
// Menu row -> Confirm (card source).
static void to_confirm_card() {
  open_update();
  select_row(Update::kRowCard);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Confirm, (int)up().phase());
}
static void confirm_and_run(bool held = true) {
  press(Key::Ok, held);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Working, (int)up().phase());
  pump();
  if (getenv("UPDATE_DEBUG")) fprintf(stderr, "phase=%d err=%d stage=%d\n", (int)up().phase(), (int)up().err(), (int)up().stage());
}

// ======================================================================================== part 1: flow

void test_sha256_mismatch_aborts_before_any_write() {
  fresh_device(other_firmware());
  const Bytes od = otadata_bytes(), b1 = bank_bytes(1), b0 = bank_bytes(0);
  put_update(build_image(), true, std::string(64, 'a'));
  to_confirm_card();
  confirm_and_run();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::HashMismatch, (int)up().err());
  TEST_ASSERT_FALSE(up().past_point_of_no_return());
  TEST_ASSERT_TRUE(od == otadata_bytes());
  TEST_ASSERT_TRUE(b1 == bank_bytes(1));
  TEST_ASSERT_TRUE(b0 == bank_bytes(0));
  TEST_ASSERT_TRUE(sd_has("/update/shipwright.bin"));  // the user's own file is never deleted
}

void test_imagecheck_failure_aborts_before_any_write() {
  struct Case {
    const char* name;
    Bytes img;
  };
  ImgOpt nomark, twomark, badchip, badsum;
  nomark.markers = 0;
  twomark.markers = 2;
  badchip.chip = 5;
  badsum.corrupt_checksum = true;
  const Case cases[] = {{"no marker", build_image(nomark)}, {"two markers", build_image(twomark)},
                        {"wrong chip", build_image(badchip)}, {"bad checksum", build_image(badsum)}};
  for (const Case& c : cases) {
    setUp();
    fresh_device(other_firmware());
    const Bytes od = otadata_bytes(), b1 = bank_bytes(1);
    put_update(c.img);  // the sha256 file matches the file: only the image rules can stop it
    to_confirm_card();
    confirm_and_run();
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)Update::Phase::Failed, (int)up().phase(), c.name);
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)Update::Err::BadImage, (int)up().err(), c.name);
    TEST_ASSERT_TRUE_MESSAGE(od == otadata_bytes(), c.name);
    TEST_ASSERT_TRUE_MESSAGE(b1 == bank_bytes(1), c.name);
    TEST_ASSERT_FALSE_MESSAGE(up().past_point_of_no_return(), c.name);
    tearDown();
  }
  setUp();  // leave a clean state for the harness teardown
}

void test_fallback_confirm_when_other_bank_lacks_marker() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  TEST_ASSERT_TRUE(up().fallback_warning());
  press(Key::Ok, false);  // a short press does not start it
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Confirm, (int)up().phase());
  press(Key::Back);  // cancel: nothing written
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Menu, (int)up().phase());
  TEST_ASSERT_TRUE(other_firmware() == bank_bytes(1));
  select_row(Update::kRowCard);
  press(Key::Ok);
  press(Key::Ok, true);  // the long press does
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Working, (int)up().phase());
}

void test_no_fallback_warning_when_other_bank_is_shipwright() {
  fresh_device(build_image());  // both banks hold Shipwright
  put_update(build_image());
  to_confirm_card();
  TEST_ASSERT_FALSE(up().fallback_warning());
  press(Key::Ok, false);  // a short press is enough
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Working, (int)up().phase());
}

void test_success_writes_state_new_to_the_correct_sector() {
  fresh_device(other_firmware());
  const Bytes img = build_image();
  put_update(img);
  hal::kv::set("sw", "boot_try", "2");
  to_confirm_card();
  confirm_and_run();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Done, (int)up().phase());
  TEST_ASSERT_TRUE(img == bank_bytes(1));
  TEST_ASSERT_EQUAL_INT((int)sys::imagecheck::Result::Ok, (int)([&] {
    hal::ota::Bank b[2];
    hal::ota::banks(b);
    return (int)sys::imagecheck::check_bank(b[1], {true});
  })());
  // seq 1 (bank 0, VALID) sat in sector 0 and keeps it; the update is seq 2 (bank 1) with state NEW in sector 1.
  uint8_t s[2][32];
  TEST_ASSERT_TRUE(hal::ota::otadata_read(s));
  const sys::otadata::Entry e0 = sys::otadata::parse(s[0]), e1 = sys::otadata::parse(s[1]);
  TEST_ASSERT_EQUAL_UINT32(1, e0.seq);
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::Valid, e0.state);
  TEST_ASSERT_EQUAL_UINT32(2, e1.seq);
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::New, e1.state);
  TEST_ASSERT_TRUE(e1.crc_ok);
  const sys::otadata::Selection sel = selection();
  TEST_ASSERT_EQUAL_INT(1, sel.bank);
  TEST_ASSERT_EQUAL_INT(1, sel.sector);
  char v[16] = "";
  hal::kv::get("sw", "boot_try", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("0", v);
  TEST_ASSERT_FALSE(H::ota_marked_valid());  // only the next boot's self-test confirms
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT(1, H::power_restart_count());
}

void test_success_from_bank_one_goes_to_bank_zero() {
  H::ota_set_dir(g_tmp.c_str());
  H::ota_set_running(1);
  put_bank(1, build_image());
  put_bank(0, other_firmware());
  put_otadata(0, 0, 2, sys::otadata::Valid);  // seq 2 (bank 1) in sector 1
  const Bytes img = build_image();
  put_update(img);
  to_confirm_card();
  confirm_and_run();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Done, (int)up().phase());
  TEST_ASSERT_TRUE(img == bank_bytes(0));
  const sys::otadata::Selection sel = selection();
  TEST_ASSERT_EQUAL_INT(0, sel.bank);
  TEST_ASSERT_EQUAL_UINT32(3, sel.seq);
  TEST_ASSERT_EQUAL_INT(0, sel.sector);
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::New, sel.state);
}

void test_otadata_readback_failure_keeps_running_bank() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  H::ota_fail_next_otadata_readback(true);
  confirm_and_run();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::SwitchFailed, (int)up().err());
  const sys::otadata::Selection sel = selection();  // the torn sector fails CRC, sector 0 still selects bank 0
  TEST_ASSERT_TRUE(sel.valid);
  TEST_ASSERT_EQUAL_INT(0, sel.bank);
}

void test_power_loss_mid_write_leaves_the_running_bank_selected() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  press(Key::Ok, true);
  // Step until the write stage has put at least one chunk into the bank, then stop stepping: the power is gone.
  int guard = 0;
  while (guard++ < 5000 && !(up().stage() == Update::Stage::Write && up().percent() > 0 && up().percent() < 100)) top()->tick();
  TEST_ASSERT_TRUE(up().stage() == Update::Stage::Write && up().percent() > 0 && up().percent() < 100);
  TEST_ASSERT_TRUE(up().past_point_of_no_return());
  // Reboot; nothing in otadata changed.
  H::reset_all();  // the reboot: the HAL forgets its open write handle, files stay as they were
  H::ota_set_dir(g_tmp.c_str());
  H::ota_set_running(0);
  H::fs_set_root(sd("").c_str());
  hal::fs::mount();
  H::power_set_battery({true, 87, 4012, false});
  sys::radio::reset();
  sh::reset();
  const sys::otadata::Selection sel = selection();
  TEST_ASSERT_TRUE(sel.valid);
  TEST_ASSERT_EQUAL_INT(0, sel.bank);
  TEST_ASSERT_EQUAL_UINT32(1, sel.seq);
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::Valid, sel.state);
  // The half-written bank is not a valid image, so a boot-time fallback would never pick it.
  hal::ota::Bank b[2];
  hal::ota::banks(b);
  TEST_ASSERT_TRUE(sys::imagecheck::check_bank(b[1], {false}) != sys::imagecheck::Result::Ok);
  // The next visit to Update starts clean and says the other firmware cannot boot.
  open_update();
  select_row(Update::kRowOther);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::OtherNotBootable, (int)up().err());
}

static jmp_buf g_sleep_jmp;
static bool g_slept = false;
static void on_deep_sleep() {
  g_slept = true;
  longjmp(g_sleep_jmp, 1);
}
static bool run_loop_until_sleep(int steps) {
  g_slept = false;
  H::power_set_deep_sleep_hook(on_deep_sleep);
  if (setjmp(g_sleep_jmp) == 0) {
    for (int i = 0; i < steps; i++) {
      sh::loop_once();
      hal::power::idle(10);
    }
  }
  H::power_set_deep_sleep_hook(nullptr);
  return g_slept;
}

void test_power_key_during_write_does_not_sleep_and_update_completes() {
  fresh_device(other_firmware());
  put_update(build_image());
  TEST_ASSERT_EQUAL((int)apps::Flow::Run, (int)sh::boot());
  for (int i = 0; i < 3000 && sh::diag().self_test() == apps::SelfTest::Pending; i++) {
    sh::loop_once();
    hal::power::idle(10);
  }
  TEST_ASSERT_TRUE(sh::diag().self_test() != apps::SelfTest::Pending);
  // let the boot self-test finish: sleep is held back while it is pending
  to_confirm_card();
  press(Key::Ok, true);
  int guard = 0;
  while (guard++ < 5000 && !(up().stage() == Update::Stage::Write && up().percent() > 0 && up().percent() < 100)) top()->tick();
  TEST_ASSERT_TRUE(up().stage() == Update::Stage::Write && up().percent() < 100);
  H::input_push(hal::input::Power, 8);
  H::input_push(0, 5);
  TEST_ASSERT_FALSE_MESSAGE(run_loop_until_sleep(40), "Power slept mid-write");
  TEST_ASSERT_TRUE(up().stage() == Update::Stage::Write || up().phase() == Update::Phase::Done);
  pump();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Done, (int)up().phase());
}

void test_cancel_before_the_first_write_changes_nothing() {
  fresh_device(other_firmware());
  const Bytes od = otadata_bytes(), b1 = bank_bytes(1);
  put_update(build_image());
  to_confirm_card();
  press(Key::Ok, true);
  top()->tick();
  top()->tick();  // inside the hash stage
  TEST_ASSERT_TRUE(up().stage() == Update::Stage::Hash || up().stage() == Update::Stage::Precheck);
  press(Key::Back);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Menu, (int)up().phase());
  TEST_ASSERT_TRUE(od == otadata_bytes());
  TEST_ASSERT_TRUE(b1 == bank_bytes(1));
}

void test_boot_other_firmware_refuses_when_other_bank_is_invalid() {
  H::ota_set_dir(g_tmp.c_str());
  H::ota_set_running(0);
  put_bank(0, build_image());
  put_otadata(1, sys::otadata::Valid, 0, 0);  // bank 1 is erased flash (no file)
  const Bytes od = otadata_bytes();
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::Refused, (int)sys::bootcommit::boot_other());
  TEST_ASSERT_TRUE(od == otadata_bytes());
  put_bank(1, Bytes(4096, 0x5A));  // garbage
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::Refused, (int)sys::bootcommit::boot_other());
  ImgOpt wrong;
  wrong.chip = 5;  // another chip's image
  put_bank(1, build_image(wrong));
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::Refused, (int)sys::bootcommit::boot_other());
  TEST_ASSERT_TRUE(od == otadata_bytes());
  // Through the screen
  open_update();
  select_row(Update::kRowOther);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::OtherNotBootable, (int)up().err());
  TEST_ASSERT_EQUAL_INT(0, H::power_restart_count());
  TEST_ASSERT_TRUE(od == otadata_bytes());
}

void test_boot_other_firmware_selects_a_valid_other_bank() {
  fresh_device(other_firmware());
  open_update();
  select_row(Update::kRowOther);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT(1, H::power_restart_count());
  const sys::otadata::Selection sel = selection();
  TEST_ASSERT_EQUAL_INT(1, sel.bank);
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::Valid, sel.state);
}

void test_commit_update_refuses_unchecked_images_and_the_running_bank() {
  fresh_device(other_firmware());  // no marker: not a Shipwright image
  const Bytes od = otadata_bytes();
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::Refused, (int)sys::bootcommit::commit_update(1));
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::NoOtherBank, (int)sys::bootcommit::commit_update(0));  // running
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::NoOtherBank, (int)sys::bootcommit::commit_update(7));
  TEST_ASSERT_TRUE(od == otadata_bytes());
  put_bank(1, build_image());
  TEST_ASSERT_EQUAL_INT((int)sys::bootcommit::Switch::Ok, (int)sys::bootcommit::commit_update(1));
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::New, selection().state);
}

void test_card_problems_are_reported_without_a_write() {
  fresh_device(other_firmware());
  const Bytes od = otadata_bytes();
  open_update();
  select_row(Update::kRowCard);
  press(Key::Ok);  // no file
  TEST_ASSERT_EQUAL_INT((int)Update::Err::NoFile, (int)up().err());
  press(Key::Back);
  press(Key::Back);
  put_update(build_image(), false);  // no checksum file
  open_update();
  select_row(Update::kRowCard);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT((int)Update::Err::NoShaFile, (int)up().err());
  press(Key::Back);
  press(Key::Back);
  H::fs_set_root(nullptr);  // no card
  open_update();
  select_row(Update::kRowCard);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT((int)Update::Err::NoCard, (int)up().err());
  TEST_ASSERT_TRUE(od == otadata_bytes());
}

void test_low_battery_is_refused_before_writing() {
  fresh_device(other_firmware());
  put_update(build_image());
  H::power_set_battery({true, 12, 3500, false});
  to_confirm_card();
  press(Key::Ok, true);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::LowBattery, (int)up().err());
  TEST_ASSERT_TRUE(other_firmware() == bank_bytes(1));
}

// ---- Dock source ----
struct Fx {
  std::string url;
  Bytes body;
};
static std::vector<Fx> g_fx;
static void fx_flush() {
  std::string js = "{";
  for (size_t i = 0; i < g_fx.size(); i++) {
    char name[32];
    snprintf(name, sizeof name, "/fx/f%zu.bin", i);
    write_file(g_tmp + name, g_fx[i].body);
    char buf[64];
    snprintf(buf, sizeof buf, "\"status\":200,\"file\":\"f%zu.bin\"", i);
    js += (i ? "," : "") + std::string("\"") + g_fx[i].url + "\":{" + buf + "}";
  }
  js += "}";
  const std::string path = g_tmp + "/fx/fixtures.json";
  write_file(path, Bytes(js.begin(), js.end()));
  TEST_ASSERT_TRUE(H::net_load_fixtures(path.c_str()));
}
static void dock_serves(const Bytes& served, const Bytes& advertised) {
  sys::settings::set_str("dock_url", "https://dock.test/dock/");
  char cat[800];
  snprintf(cat, sizeof cat,
           "{\"dock\":1,\"updated\":\"2026-11-13T00:00:00Z\",\"base\":\"https://dock.test/dock/\",\"items\":[],"
           "\"firmware\":{\"board\":\"x4c\",\"version\":\"0.0.2\",\"path\":\"firmware/shipwright.bin\",\"size\":%zu,\"sha256\":\"%s\"}}",
           advertised.size(), sha_hex(advertised).c_str());
  g_fx.clear();
  g_fx.push_back({"https://dock.test/dock/catalog.json", Bytes(cat, cat + strlen(cat))});
  g_fx.push_back({"https://dock.test/dock/firmware/shipwright.bin", served});
  fx_flush();
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
}
static void dock_to_confirm() {
  open_update();
  select_row(Update::kRowDock);
  press(Key::Ok);
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Fetching, (int)up().phase());
  pump();
}

void test_dock_firmware_source_updates_through_the_card_file() {
  fresh_device(other_firmware());
  const Bytes img = build_image();
  dock_serves(img, img);
  dock_to_confirm();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Confirm, (int)up().phase());
  TEST_ASSERT_TRUE(up().fallback_warning());
  TEST_ASSERT_TRUE(other_firmware() == bank_bytes(1));  // fetching and confirming wrote nothing
  confirm_and_run();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Done, (int)up().phase());
  TEST_ASSERT_TRUE(img == bank_bytes(1));
  TEST_ASSERT_TRUE(img == read_file(sd("/update/shipwright.bin")));
  TEST_ASSERT_FALSE(sd_has("/update/shipwright.bin.part"));
  TEST_ASSERT_EQUAL_UINT32(sys::otadata::New, selection().state);
  TEST_ASSERT_EQUAL_INT(1, selection().bank);
}

void test_dock_corrupted_download_never_reaches_a_bank() {
  fresh_device(other_firmware());
  Bytes bad = build_image();
  bad[1000] ^= 0xFF;  // same size, different bytes
  dock_serves(bad, build_image());
  const Bytes od = otadata_bytes();
  dock_to_confirm();
  confirm_and_run();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::HashMismatch, (int)up().err());
  TEST_ASSERT_TRUE(other_firmware() == bank_bytes(1));
  TEST_ASSERT_TRUE(od == otadata_bytes());
  TEST_ASSERT_FALSE(sd_has("/update/shipwright.bin"));  // a bad download is removed
  TEST_ASSERT_FALSE(sd_has("/update/shipwright.bin.part"));
}

void test_dock_without_firmware_entry_or_wifi() {
  fresh_device(other_firmware());
  open_update();
  select_row(Update::kRowDock);
  press(Key::Ok);
  pump();
  TEST_ASSERT_EQUAL_INT((int)Update::Phase::Failed, (int)up().phase());
  TEST_ASSERT_EQUAL_INT((int)Update::Err::Offline, (int)up().err());
  // catalogue without a firmware entry
  sys::settings::set_str("dock_url", "https://dock.test/dock/");
  const char* cat = "{\"dock\":1,\"updated\":\"x\",\"base\":\"https://dock.test/dock/\",\"items\":[]}";
  g_fx.clear();
  g_fx.push_back({"https://dock.test/dock/catalog.json", Bytes(cat, cat + strlen(cat))});
  fx_flush();
  TEST_ASSERT_TRUE(hal::net::wifi_on());
  TEST_ASSERT_TRUE(hal::net::join("home", "pw", 1000));
  press(Key::Ok);  // back to the menu
  select_row(Update::kRowDock);
  press(Key::Ok);
  pump();
  TEST_ASSERT_EQUAL_INT((int)Update::Err::NoDockFirmware, (int)up().err());
}

// ======================================================================================== part 2: screens (goldens)
static void write_png(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes out(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, out.data(), out.size());
  TEST_ASSERT_TRUE(n > 0);
  out.resize(n);
  const std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_png(path, out);
    return;
  }
  bool ok = false;
  const Bytes want = read_file(path, &ok);
  if (!ok) {
    write_png(std::string("test/golden/") + name + ".actual.png", out);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != out) {
    write_png(std::string("test/golden/") + name + ".actual.png", out);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}
static void draw_top() { top()->draw(); }

void test_screen_menu() {
  fresh_device(other_firmware());
  put_update(build_image());
  open_update();
  draw_top();
  check_golden("update_menu");
}
void test_screen_menu_nothing_ready() {
  H::ota_set_dir(g_tmp.c_str());
  H::ota_set_running(0);
  put_bank(0, build_image());
  put_otadata(1, sys::otadata::Valid, 0, 0);
  open_update();
  select_row(Update::kRowOther);
  draw_top();
  check_golden("update_menu_empty");
}
void test_screen_confirm_fallback() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  draw_top();
  check_golden("update_confirm_fallback");
}
void test_screen_confirm_plain() {
  fresh_device(build_image());
  put_update(build_image());
  to_confirm_card();
  draw_top();
  check_golden("update_confirm_plain");
}
void test_screen_writing_midway() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  press(Key::Ok, true);
  int guard = 0;
  while (guard++ < 5000 && !(up().stage() == Update::Stage::Write && up().percent() >= 50)) top()->tick();
  TEST_ASSERT_TRUE(up().stage() == Update::Stage::Write);
  draw_top();
  check_golden("update_writing");
}
void test_screen_done() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  confirm_and_run();
  draw_top();
  check_golden("update_done");
}
void test_screen_failed_hash() {
  fresh_device(other_firmware());
  put_update(build_image(), true, std::string(64, 'b'));
  to_confirm_card();
  confirm_and_run();
  draw_top();
  check_golden("update_failed_hash");
}
void test_screen_failed_after_write_started() {
  fresh_device(other_firmware());
  put_update(build_image());
  to_confirm_card();
  H::ota_fail_next_otadata_readback(true);
  confirm_and_run();
  TEST_ASSERT_TRUE(up().past_point_of_no_return());
  draw_top();
  check_golden("update_failed_switch");
}

// ---- device OTA call sequence (audit F4): no whole-bank erase, watchdog fed between sector-sized chunks ----
struct FakeOtaApi {
  std::vector<std::string> log;
  std::vector<size_t> sizes;
  uint32_t opened_with = 0;
  bool fail_write_at = false;
  bool open(uint32_t size) {
    opened_with = size;
    log.push_back("open");
    return true;
  }
  bool write(const uint8_t*, size_t n) {
    log.push_back("write");
    sizes.push_back(n);
    return !fail_write_at;
  }
  void feed_wdt() { log.push_back("feed"); }
};

void test_ota_flow_opens_sequential_not_whole_bank_erase() {
  FakeOtaApi a;
  TEST_ASSERT_TRUE(hal::ota_flow::open_bank(a));
  TEST_ASSERT_EQUAL_UINT32(0xfffffffeu, a.opened_with);  // OTA_WITH_SEQUENTIAL_WRITES, never a size that erases it all
  TEST_ASSERT_NOT_EQUAL_UINT32(0xffffffffu, a.opened_with);  // OTA_SIZE_UNKNOWN erases the whole bank in one call
}

void test_ota_flow_feeds_watchdog_around_every_chunk() {
  FakeOtaApi a;
  static uint8_t buf[3 * 4096 + 100];
  TEST_ASSERT_TRUE(hal::ota_flow::write_chunked(a, buf, sizeof buf));
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)a.sizes.size());
  for (int i = 0; i < 3; i++) TEST_ASSERT_EQUAL_UINT32(4096, (uint32_t)a.sizes[i]);
  TEST_ASSERT_EQUAL_UINT32(100, (uint32_t)a.sizes[3]);
  // feed before every write, and once more after the last
  size_t writes = 0;
  for (size_t i = 0; i < a.log.size(); i++) {
    if (a.log[i] == "write") {
      writes++;
      TEST_ASSERT_TRUE(i > 0 && a.log[i - 1] == "feed");
    }
  }
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)writes);
  TEST_ASSERT_EQUAL_STRING("feed", a.log.back().c_str());
}

void test_ota_flow_write_failure_stops() {
  FakeOtaApi a;
  a.fail_write_at = true;
  static uint8_t buf[9000];
  TEST_ASSERT_FALSE(hal::ota_flow::write_chunked(a, buf, sizeof buf));
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)a.sizes.size());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_sha256_mismatch_aborts_before_any_write);
  RUN_TEST(test_imagecheck_failure_aborts_before_any_write);
  RUN_TEST(test_fallback_confirm_when_other_bank_lacks_marker);
  RUN_TEST(test_no_fallback_warning_when_other_bank_is_shipwright);
  RUN_TEST(test_success_writes_state_new_to_the_correct_sector);
  RUN_TEST(test_success_from_bank_one_goes_to_bank_zero);
  RUN_TEST(test_otadata_readback_failure_keeps_running_bank);
  RUN_TEST(test_power_loss_mid_write_leaves_the_running_bank_selected);
  RUN_TEST(test_power_key_during_write_does_not_sleep_and_update_completes);
  RUN_TEST(test_cancel_before_the_first_write_changes_nothing);
  RUN_TEST(test_boot_other_firmware_refuses_when_other_bank_is_invalid);
  RUN_TEST(test_boot_other_firmware_selects_a_valid_other_bank);
  RUN_TEST(test_commit_update_refuses_unchecked_images_and_the_running_bank);
  RUN_TEST(test_card_problems_are_reported_without_a_write);
  RUN_TEST(test_low_battery_is_refused_before_writing);
  RUN_TEST(test_dock_firmware_source_updates_through_the_card_file);
  RUN_TEST(test_dock_corrupted_download_never_reaches_a_bank);
  RUN_TEST(test_dock_without_firmware_entry_or_wifi);
  RUN_TEST(test_screen_menu);
  RUN_TEST(test_screen_menu_nothing_ready);
  RUN_TEST(test_screen_confirm_fallback);
  RUN_TEST(test_screen_confirm_plain);
  RUN_TEST(test_screen_writing_midway);
  RUN_TEST(test_screen_done);
  RUN_TEST(test_screen_failed_hash);
  RUN_TEST(test_screen_failed_after_write_started);
  RUN_TEST(test_ota_flow_opens_sequential_not_whole_bank_erase);
  RUN_TEST(test_ota_flow_feeds_watchdog_around_every_chunk);
  RUN_TEST(test_ota_flow_write_failure_stops);
  return UNITY_END();
}
