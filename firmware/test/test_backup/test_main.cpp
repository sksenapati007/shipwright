// test_backup: settings backup and restore. Part 1 is sys::backup (vectors shared with Harbor, build/apply, the card
// files, the boot hook, secrets never leaving the device). Part 2 is the Settings > Backup & restore screens
// (goldens test/golden/backup_*.png; UPDATE_GOLDEN=1 rewrites them).
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unity.h>
#include <vector>

#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/target.h"
#include "hal/clock.h"
#include "hal/display.h"
#include "hal/fs.h"
#include "hal/host/hooks.h"
#include "hal/kv.h"
#include "input/keys.h"
#include "net/cities.h"
#include "sys/backup.h"
#include "sys/fsutil.h"
#include "sys/reset.h"
#include "sys/secrets.h"
#include "sys/settings.h"

namespace H = hal::host;
namespace sh = apps::shell;
namespace bk = sys::backup;
using input::Key;
typedef std::vector<uint8_t> Bytes;

static std::string g_tmp;

static std::string sd(const char* rel) { return g_tmp + "/sd" + rel; }
static void put(const char* rel, const std::string& body) {
  std::string path = sd(rel);
  for (size_t i = 1; i < path.size(); i++)
    if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(body.data(), 1, body.size(), f);
  fclose(f);
}
static std::string slurp(const std::string& path, bool* ok = nullptr) {
  FILE* f = fopen(path.c_str(), "rb");
  if (ok) *ok = f != nullptr;
  if (!f) return "";
  std::string s;
  char b[1024];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
  fclose(f);
  return s;
}
static bool has_file(const char* rel) {
  struct stat st;
  return stat(sd(rel).c_str(), &st) == 0;
}
static std::vector<std::string> dir_names(const char* rel) {
  std::vector<std::string> v;
  DIR* d = opendir(sd(rel).c_str());
  if (!d) return v;
  while (dirent* e = readdir(d))
    if (e->d_name[0] != '.') v.push_back(e->d_name);
  closedir(d);
  return v;
}

void setUp() {
  H::reset_all();
  sys::settings::reset();
  sys::reset::clear_request();
  sh::reset();
  sh::settings_reset();
  mkdir(".pio", 0755);
  char tmpl[] = ".pio/backup_XXXXXX";
  char* d = mkdtemp(tmpl);
  TEST_ASSERT_NOT_NULL(d);
  g_tmp = d;
  mkdir(sd("").c_str(), 0755);
  H::fs_set_root(sd("").c_str());
  hal::fs::mount();
  hal::clock::set(1794571200);  // 2026-11-13 12:00:00 UTC
  H::power_set_battery({true, 87, 4012, false});
  H::power_set_heap(212 * 1024, 96 * 1024);
  H::display_set_controller(hal::display::Ctl::SSD1677, 0x01);
}
void tearDown() {
  sh::reset();
  sh::settings_reset();
  std::string cmd = "rm -rf '" + g_tmp + "'";
  (void)!system(cmd.c_str());
}

// ---------------------------------------------------------------------------------------------- vectors
static Bytes unhex(const std::string& h) {
  Bytes o;
  for (size_t i = 0; i + 1 < h.size(); i += 2) o.push_back((uint8_t)strtoul(h.substr(i, 2).c_str(), nullptr, 16));
  return o;
}
// The vectors file is written one field per line (json.dumps indent=1); read it line by line.
static std::string field(const std::string& line, const char* name) {
  const std::string k = std::string("\"") + name + "\": ";
  size_t p = line.find(k);
  if (p == std::string::npos || line.find_first_not_of(' ') != p) return "\x01";
  std::string v = line.substr(p + k.size());
  while (!v.empty() && (v.back() == ',' || v.back() == '\n' || v.back() == '\r')) v.pop_back();
  if (v.size() >= 2 && v[0] == '"') v = v.substr(1, v.size() - 2);
  return v;
}

void test_vectors_file_agrees_with_the_validator() {
  bool ok = false;
  const std::string text = slurp("../docs/protocol/backup-vectors.json", &ok);
  TEST_ASSERT_TRUE_MESSAGE(ok, "docs/protocol/backup-vectors.json missing");
  size_t pos = 0;
  std::string name, hex, error, keys;
  bool want_ok = false, in_case = false;
  int cases = 0, ok_cases = 0;
  auto finish = [&]() {
    if (!in_case) return;
    Bytes b = unhex(hex);
    bk::Parsed p;
    const bk::Err e = bk::validate((const char*)b.data(), b.size(), &p);
    const std::string msg = "vector: " + name;
    if (want_ok) {
      TEST_ASSERT_EQUAL_STRING_MESSAGE("ok", bk::err_name(e), msg.c_str());
      TEST_ASSERT_EQUAL_STRING_MESSAGE(keys.c_str(), bk::keys_line(p).c_str(), msg.c_str());
      ok_cases++;
    } else {
      TEST_ASSERT_EQUAL_STRING_MESSAGE(error.c_str(), bk::err_name(e), msg.c_str());
    }
    cases++;
    in_case = false;
  };
  while (pos < text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = text.substr(pos, nl - pos);
    pos = nl + 1;
    std::string v;
    if ((v = field(line, "name")) != "\x01") {
      finish();
      in_case = true;
      name = v;
      hex = error = keys = "";
      want_ok = false;
    } else if ((v = field(line, "hex")) != "\x01") hex = v;
    else if ((v = field(line, "ok")) != "\x01") want_ok = v == "true";
    else if ((v = field(line, "error")) != "\x01") error = v;
    else if ((v = field(line, "keys")) != "\x01") keys = v;
  }
  finish();
  TEST_ASSERT_TRUE_MESSAGE(cases >= 50, "too few vectors");
  TEST_ASSERT_TRUE(ok_cases >= 8);
}

// ---------------------------------------------------------------------------------------------- build / apply
static void seed_settings() {
  sys::settings::set_int("sleep.idle_s", 600);
  sys::settings::set_str("reader.font", "serif");
  sys::settings::set_bool("clock.24h", true);
  sys::settings::set_str("dock_url", "https://example.org/dock/");
  sys::settings::set_raw("tz", "{\"offset_min\":60,\"next_change_unix\":1900000000,\"next_offset_min\":120}");
  sys::settings::set_int("clock.last_sync", 1794000000);  // device specific: not saved
  sys::settings::set_int("clock.drift_ppm", 12);
  sys::settings::set_str("acct.x", "token-in-settings-file");  // a stray secret-looking key: not saved
  sys::settings::save();
}

void test_lock_screen_keys_validate() {
  bk::Parsed p;
  const char* ok = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"news\",\"lock.every\":-1,\"lock.quiet\":true}}";
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(ok, strlen(ok), &p)));
  const char* bad = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"hologram\"}}";
  TEST_ASSERT_TRUE(strcmp("ok", bk::err_name(bk::validate(bad, strlen(bad), &p))) != 0);
  const char* smart = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"smart\"}}";
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(smart, strlen(smart), &p)));
  const char* tw = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"timeweather\",\"lock.every\":1}}";
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(tw, strlen(tw), &p)));
  const char* thought = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"thought\",\"lock.every\":-1}}";
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(thought, strlen(thought), &p)));
  const char* thought_bad = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"thought-of-the-day\"}}";
  TEST_ASSERT_TRUE(strcmp("ok", bk::err_name(bk::validate(thought_bad, strlen(thought_bad), &p))) != 0);
  const char* shloka = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"shloka\",\"lock.every\":-1}}";
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(shloka, strlen(shloka), &p)));
  for (const char* wrong : {"shlokas", "Shloka", "shloka-of-the-day", ""}) {
    const std::string d = std::string("{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"") + wrong + "\"}}";
    TEST_ASSERT_TRUE_MESSAGE(strcmp("ok", bk::err_name(bk::validate(d.c_str(), d.size(), &p))) != 0, wrong);
  }
  const char* tw_bad = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"lock.mode\":\"time-weather\"}}";
  TEST_ASSERT_TRUE(strcmp("ok", bk::err_name(bk::validate(tw_bad, strlen(tw_bad), &p))) != 0);
}

void test_weather_city_index_validates() {
  bk::Parsed p;
  const char* head = "{\"kind\":\"shipwright-settings\",\"schema\":1,\"created\":\"20261113-1200\",\"settings\":{\"weather.cur\":";
  for (const char* v : {"0", "2", "4"}) {
    const std::string d = std::string(head) + v + "}}";
    TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(d.c_str(), d.size(), &p)));
  }
  for (const char* v : {"5", "-1", "\"2\"", "true"}) {
    const std::string d = std::string(head) + v + "}}";
    TEST_ASSERT_TRUE(strcmp("ok", bk::err_name(bk::validate(d.c_str(), d.size(), &p))) != 0);
  }
}

void test_build_saves_whitelisted_settings_and_no_secrets() {
  seed_settings();
  sys::secrets::wifi_save("HomeNet", "hunter2hunter2");
  hal::kv::set("sw_sec", "acct.github", "ghp_TOPSECRET");
  hal::kv::set("sw_disp", "e0_1", "1500");
  hal::kv::set("sw_disp", "faults", "3");
  const std::string j = bk::build("20261113-1200");
  TEST_ASSERT_TRUE(j.size() < bk::kMaxBytes);
  TEST_ASSERT_NULL(strstr(j.c_str(), "hunter2"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "HomeNet"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "TOPSECRET"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "wifi"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "acct"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "last_sync"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "drift"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "faults"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"schema\":1"));
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  const std::string keys = bk::keys_line(p);
  TEST_ASSERT_NOT_NULL(strstr(keys.c_str(), "sleep.idle_s"));
  TEST_ASSERT_NOT_NULL(strstr(keys.c_str(), "tz"));
  TEST_ASSERT_NOT_NULL(strstr(keys.c_str(), "nvs:sw_disp.e0_1"));
}

void test_restore_round_trip_merges_and_leaves_secrets_alone() {
  seed_settings();
  hal::kv::set("sw_disp", "e0_1", "1500");
  sys::secrets::wifi_save("HomeNet", "hunter2hunter2");
  const std::string j = bk::build("20261113-1200");
  // Change everything, then restore.
  sys::settings::reset();
  sys::settings::set_int("sleep.idle_s", 120);
  sys::settings::set_str("home.pins", "keepme");  // not in the backup? it is whitelisted but absent: untouched
  hal::kv::set("sw_disp", "e0_1", "9");
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_TRUE(bk::apply(p));
  TEST_ASSERT_EQUAL(600, sys::settings::get_int("sleep.idle_s"));
  char v[64];
  sys::settings::get_str("reader.font", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("serif", v);
  sys::settings::get_str("dock_url", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("https://example.org/dock/", v);
  TEST_ASSERT_TRUE(sys::settings::get_bool("clock.24h"));
  std::string tz;
  TEST_ASSERT_TRUE(sys::settings::get_raw("tz", tz));
  TEST_ASSERT_NOT_NULL(strstr(tz.c_str(), "1900000000"));
  sys::settings::get_str("home.pins", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("keepme", v);
  TEST_ASSERT_TRUE(hal::kv::get("sw_disp", "e0_1", v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("1500", v);
  TEST_ASSERT_EQUAL(1, sys::secrets::wifi_count());  // untouched
  // It was saved to the card too.
  sys::settings::reset();
  TEST_ASSERT_TRUE(sys::settings::load());
  TEST_ASSERT_EQUAL(600, sys::settings::get_int("sleep.idle_s"));
}

void test_home_frequent_setting_is_backed_up_and_usage_is_not() {
  sys::settings::set_int("home.frequent", 0);
  // Launch counts live in /data/usage.json (Phase 10, H1) and never reach a backup (privacy).
  const char* usage = "{\"v\":1,\"q\":3,\"e\":[[\"SecretShip.lua\",3000,20000,3]]}";
  TEST_ASSERT_TRUE(sys::fsutil::write_atomic("/data/usage.json", usage, strlen(usage)));
  const std::string j = bk::build("20261113-1200");
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"home.frequent\":false"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "SecretShip"));
  TEST_ASSERT_NULL(strstr(j.c_str(), "usage"));
  sys::settings::reset();  // default on
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("home.frequent", 1));
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_TRUE(bk::apply(p));
  TEST_ASSERT_EQUAL(0, sys::settings::get_int("home.frequent", 1));
  const char* bad = "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"home.frequent\":3}}";
  TEST_ASSERT_EQUAL_STRING("bad_value", bk::err_name(bk::validate(bad, strlen(bad), &p)));
}

// ---------------------------------------------------------------------------------------------- card files
static const char* kHead = "{\"schema\":1,\"kind\":\"shipwright-settings\",";

void test_build_contains_the_city_list() {
  net::openmeteo::CityList l;
  l.n = 2;
  snprintf(l.c[0].name, sizeof l.c[0].name, "Oslo");
  l.c[0].lat = 59.91, l.c[0].lon = 10.75;
  snprintf(l.c[1].name, sizeof l.c[1].name, "Z\xC3\xBCrich \"x\"");  // non-ASCII dropped, quote escaped
  l.c[1].lat = 47.37, l.c[1].lon = 8.54;
  TEST_ASSERT_TRUE(net::openmeteo::save_cities(l));
  const std::string j = bk::build("20261113-1200");
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"cities\":[{\"name\":\"Oslo\",\"lat\":59.9100,\"lon\":10.7500}"));
  TEST_ASSERT_NOT_NULL(strstr(j.c_str(), "\"name\":\"Zrich \\\"x\\\"\""));
  TEST_ASSERT_NULL(strstr(j.c_str(), "\"q\""));
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_TRUE(p.has_cities);
  TEST_ASSERT_EQUAL(2, (int)p.cities.size());
  TEST_ASSERT_NOT_NULL(strstr(bk::keys_line(p).c_str(), "cities"));
}

void test_build_without_a_list_on_card_carries_the_five_defaults() {
  const std::string j = bk::build("20261113-1200");
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_EQUAL(5, (int)p.cities.size());
}

void test_restore_applies_the_list_and_clamps_weather_cur() {
  sys::settings::set_int("weather.cur", 4);
  sys::settings::save();
  const std::string j = std::string(kHead) +
      "\"cities\":[{\"name\":\"Oslo\",\"lat\":59.91,\"lon\":10.75},{\"name\":\"Lima\",\"lat\":-12.04,\"lon\":-77.03}]}";
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_TRUE(bk::apply(p));
  TEST_ASSERT_TRUE(has_file("/data/cities.json"));
  net::openmeteo::CityList l;
  net::openmeteo::load_cities(l);
  TEST_ASSERT_EQUAL(2, l.n);
  TEST_ASSERT_EQUAL_STRING("Lima", l.c[1].name);
  TEST_ASSERT_TRUE(l.c[1].lon < -77.02 && l.c[1].lon > -77.04);
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("weather.cur"));  // 4 clamped to the last city
  // no leftover temp file
  for (const std::string& n : dir_names("/data")) TEST_ASSERT_NULL(strstr(n.c_str(), ".tmp"));
}

void test_restore_keeps_weather_cur_when_inside_the_list() {
  sys::settings::set_int("weather.cur", 1);
  const std::string j = std::string(kHead) + "\"cities\":[{\"name\":\"A\",\"lat\":1,\"lon\":1},{\"name\":\"B\",\"lat\":2,\"lon\":2}]}";
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_TRUE(bk::apply(p));
  TEST_ASSERT_EQUAL(1, sys::settings::get_int("weather.cur"));
}

void test_old_backup_keeps_the_current_list() {
  net::openmeteo::CityList l;
  l.n = 1;
  snprintf(l.c[0].name, sizeof l.c[0].name, "Keepville");
  l.c[0].lat = 10, l.c[0].lon = 20;
  TEST_ASSERT_TRUE(net::openmeteo::save_cities(l));
  sys::settings::set_int("weather.cur", 0);
  const std::string j = std::string(kHead) + "\"settings\":{\"sleep.idle_s\":600}}";
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(j.data(), j.size(), &p)));
  TEST_ASSERT_FALSE(p.has_cities);
  TEST_ASSERT_TRUE(bk::apply(p));
  net::openmeteo::CityList m;
  net::openmeteo::load_cities(m);
  TEST_ASSERT_EQUAL(1, m.n);
  TEST_ASSERT_EQUAL_STRING("Keepville", m.c[0].name);
}

void test_invalid_lists_are_refused_and_change_nothing() {
  const char* bad[] = {"\"cities\":[]", "\"cities\":{}", "\"cities\":[{\"name\":\"x\",\"lat\":91,\"lon\":0}]",
                       "\"cities\":[{\"name\":\"x\",\"lat\":0,\"lon\":0,\"q\":\"y\"}]"};
  const char* want[] = {"bad_value", "bad_schema", "bad_value", "unknown_key"};
  for (int i = 0; i < 4; i++) {
    const std::string j = std::string(kHead) + bad[i] + "}";
    bk::Parsed p;
    TEST_ASSERT_EQUAL_STRING(want[i], bk::err_name(bk::validate(j.data(), j.size(), &p)));
  }
  TEST_ASSERT_FALSE(has_file("/data/cities.json"));
}

void test_stamp_and_create_name() {
  char s[16];
  bk::stamp(1794571200, s);
  TEST_ASSERT_EQUAL_STRING("20261113-1200", s);
  bk::stamp(0, s);
  TEST_ASSERT_EQUAL_STRING("00000000-0000", s);
  seed_settings();
  char name[bk::kNameCap];
  TEST_ASSERT_TRUE(bk::create(1794571200 + 3600 * 5 + 60 * 7, name, sizeof name));
  TEST_ASSERT_EQUAL_STRING("settings-20261113-1707.json", name);
  bool ok = false;
  const std::string body = slurp(sd("/data/backup/settings-20261113-1707.json"), &ok);
  TEST_ASSERT_TRUE(ok);
  bk::Parsed p;
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::validate(body.data(), body.size(), &p)));
  TEST_ASSERT_NOT_NULL(strstr(body.c_str(), "20261113-1707"));
  TEST_ASSERT_TRUE(sys::fsutil::path_ok("/data/backup/settings-20261113-1707.json"));  // Harbor can GET it
  TEST_ASSERT_TRUE(sys::fsutil::path_ok(bk::kRestorePath));                           // and PUT the restore file
  TEST_ASSERT_TRUE(sys::fsutil::path_ok(bk::kPatchPath));
}

void test_create_without_card_fails_cleanly() {
  H::fs_set_root(nullptr);
  char name[bk::kNameCap];
  TEST_ASSERT_FALSE(bk::create(1794571200, name, sizeof name));
}

void test_list_is_newest_first_capped_and_filtered() {
  put("/data/backup/settings-20260101-0000.json", "{}");
  put("/data/backup/settings-20261113-1200.json", "{}");
  put("/data/backup/settings-20261113-1159.json", "{}");
  put("/data/backup/settings-00000000-0000.json", "{}");
  put("/data/backup/notes.txt", "x");
  put("/data/backup/settings-2026.json", "{}");
  put("/data/backup/restore-applied-20261113-1200.json", "{}");
  put("/data/backup/settings-20261113-1200.json.tmp", "{}");
  char names[bk::kListMax][bk::kNameCap];
  int n = bk::list(names, bk::kListMax);
  TEST_ASSERT_EQUAL(4, n);
  TEST_ASSERT_EQUAL_STRING("settings-20261113-1200.json", names[0]);
  TEST_ASSERT_EQUAL_STRING("settings-20261113-1159.json", names[1]);
  TEST_ASSERT_EQUAL_STRING("settings-20260101-0000.json", names[2]);
  TEST_ASSERT_EQUAL_STRING("settings-00000000-0000.json", names[3]);
  for (int i = 0; i < 12; i++) {
    char p[96];
    snprintf(p, sizeof p, "/data/backup/settings-2025%02d01-0900.json", i + 1);
    put(p, "{}");
  }
  n = bk::list(names, bk::kListMax);
  TEST_ASSERT_EQUAL(10, n);
  TEST_ASSERT_EQUAL_STRING("settings-20261113-1200.json", names[0]);
  H::fs_set_root(nullptr);
  TEST_ASSERT_EQUAL(0, bk::list(names, bk::kListMax));
}

void test_restore_by_name() {
  sys::settings::set_int("sleep.idle_s", 600);
  char name[bk::kNameCap];
  TEST_ASSERT_TRUE(bk::create(1794571200, name, sizeof name));
  sys::settings::set_int("sleep.idle_s", 120);
  TEST_ASSERT_EQUAL_STRING("ok", bk::err_name(bk::restore(name)));
  TEST_ASSERT_EQUAL(600, sys::settings::get_int("sleep.idle_s"));
  TEST_ASSERT_EQUAL_STRING("io", bk::err_name(bk::restore("settings-19990101-0000.json")));
  TEST_ASSERT_EQUAL_STRING("io", bk::err_name(bk::restore("../settings.json")));  // a plain file name only
  TEST_ASSERT_EQUAL_STRING("io", bk::err_name(bk::restore("sub/x.json")));
}

void test_restore_of_a_bad_file_changes_nothing() {
  sys::settings::set_int("sleep.idle_s", 120);
  put("/data/backup/settings-20261113-1200.json",
      "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"sleep.idle_s\":600,\"reader.font\":\"comic\"}}");
  TEST_ASSERT_EQUAL_STRING("bad_value", bk::err_name(bk::restore("settings-20261113-1200.json")));
  TEST_ASSERT_EQUAL(120, sys::settings::get_int("sleep.idle_s"));  // nothing applied, not even the valid key
}

// ---------------------------------------------------------------------------------------------- boot hook
static const char* kGoodRestore =
    "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"sleep.idle_s\":900,\"dock_url\":\"https://d.example/\"}}";

void test_boot_applies_restore_json_once_and_renames_it() {
  sys::secrets::wifi_save("HomeNet", "hunter2hunter2");
  put("/data/backup/restore.json", kGoodRestore);
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Restored);
  TEST_ASSERT_EQUAL(900, sys::settings::get_int("sleep.idle_s"));
  char v[64];
  sys::settings::get_str("dock_url", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("https://d.example/", v);
  TEST_ASSERT_FALSE(has_file("/data/backup/restore.json"));
  TEST_ASSERT_TRUE(has_file("/data/backup/restore-applied-20261113-1200.json"));
  TEST_ASSERT_EQUAL(1, sys::secrets::wifi_count());
  const char* line = nullptr;
  TEST_ASSERT_TRUE(bk::take_notice(&line));
  TEST_ASSERT_EQUAL_STRING("Settings restored", line);
  TEST_ASSERT_FALSE(bk::take_notice(&line));  // once
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::None);  // nothing left to do
  TEST_ASSERT_FALSE(bk::take_notice(&line));
  // The change is on the card: a fresh load sees it.
  sys::settings::reset();
  sys::settings::load();
  TEST_ASSERT_EQUAL(900, sys::settings::get_int("sleep.idle_s"));
}

void test_boot_patch_json_with_only_dock_url() {
  sys::settings::set_int("sleep.idle_s", 120);
  put("/data/backup/patch.json", "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"dock_url\":\"https://d.example/\"}}");
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Restored);
  char v[64];
  sys::settings::get_str("dock_url", v, sizeof v);
  TEST_ASSERT_EQUAL_STRING("https://d.example/", v);
  TEST_ASSERT_EQUAL(120, sys::settings::get_int("sleep.idle_s"));
  TEST_ASSERT_FALSE(has_file("/data/backup/patch.json"));
  TEST_ASSERT_TRUE(has_file("/data/backup/patch-applied-20261113-1200.json"));
}

void test_harbor_keep_is_not_restorable_nor_exported() {
  sys::settings::set_bool("harbor.keep", false);
  put("/data/backup/patch.json", "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"harbor.keep\":true}}");
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Rejected);
  TEST_ASSERT_FALSE(sys::settings::get_bool("harbor.keep"));
  TEST_ASSERT_TRUE(has_file("/data/backup/patch-rejected-20261113-1200.json"));
  sys::settings::set_bool("harbor.keep", true);
  char name[bk::kNameCap];
  TEST_ASSERT_TRUE(bk::create(1794571200, name, sizeof name));
  std::string body = slurp(sd((std::string("/data/backup/") + name).c_str()));
  TEST_ASSERT_TRUE(body.find("harbor.keep") == std::string::npos);
}

void test_boot_rejects_a_bad_file_renames_it_and_notices() {
  sys::settings::set_int("sleep.idle_s", 120);
  put("/data/backup/restore.json",
      "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"sleep.idle_s\":900,\"wifi.0\":\"x\"}}");
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Rejected);
  TEST_ASSERT_EQUAL(120, sys::settings::get_int("sleep.idle_s"));
  TEST_ASSERT_FALSE(has_file("/data/backup/restore.json"));
  TEST_ASSERT_TRUE(has_file("/data/backup/restore-rejected-20261113-1200.json"));
  const char* line = nullptr;
  TEST_ASSERT_TRUE(bk::take_notice(&line));
  TEST_ASSERT_NOT_NULL(strstr(line, "rejected"));
  TEST_ASSERT_NOT_NULL(strstr(line, "unknown_key"));
  TEST_ASSERT_FALSE(bk::take_notice(&line));
}

void test_boot_rejects_an_oversized_file() {
  std::string big(bk::kMaxBytes + 100, ' ');
  put("/data/backup/restore.json", big);
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Rejected);
  TEST_ASSERT_TRUE(has_file("/data/backup/restore-rejected-20261113-1200.json"));
}

void test_boot_without_a_card_or_files_does_nothing() {
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::None);
  H::fs_set_root(nullptr);
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::None);
  const char* line;
  TEST_ASSERT_FALSE(bk::take_notice(&line));
}

void test_boot_with_unset_clock_still_renames() {
  hal::clock::set(0);
  put("/data/backup/restore.json", kGoodRestore);
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Restored);
  TEST_ASSERT_TRUE(has_file("/data/backup/restore-applied-00000000-0000.json"));
  put("/data/backup/restore.json", kGoodRestore);  // again: the target name exists
  TEST_ASSERT_TRUE(bk::boot_apply() == bk::Boot::Restored);
  TEST_ASSERT_FALSE(has_file("/data/backup/restore.json"));
}

// ---------------------------------------------------------------------------------------------- screens (goldens)
static Bytes encode_screen() {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  Bytes out(gfx::png_size_bound(gfx::W, gfx::H, gfx::LOGICAL_STRIDE));
  size_t n = gfx::png_encode(logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE, out.data(), out.size());
  TEST_ASSERT_TRUE(n > 0);
  out.resize(n);
  return out;
}
static void write_bytes(const std::string& path, const Bytes& b) {
  FILE* f = fopen(path.c_str(), "wb");
  TEST_ASSERT_NOT_NULL(f);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}
static void check_golden(const char* name) {
  const Bytes now = encode_screen();
  const std::string path = std::string("test/golden/") + name + ".png";
  if (getenv("UPDATE_GOLDEN")) {
    mkdir("test/golden", 0755);
    write_bytes(path, now);
    return;
  }
  bool ok = false;
  const std::string want = slurp(path, &ok);
  if (!ok) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden missing (run with UPDATE_GOLDEN=1)");
  }
  if (want != std::string(now.begin(), now.end())) {
    write_bytes(std::string("test/golden/") + name + ".actual.png", now);
    TEST_FAIL_MESSAGE("golden mismatch; see <name>.actual.png");
  }
}

static const ui::Screen* top() { return sh::stack().top(); }
static void press(Key k) { top()->key(k, false); }
static void draw_top() { top()->draw(); }
// Settings > Backup & restore. The row is the last of the Settings list (index 16; appended so other screens' row numbers stay put).
static void open_backup_menu() {
  sh::push(&sh::settings_screen);
  for (int i = 0; i < 16; i++) press(Key::Next);
  press(Key::Ok);
  TEST_ASSERT_TRUE(top() != &sh::settings_screen);
}

void test_screen_menu_and_save() {
  open_backup_menu();
  draw_top();
  check_golden("backup_menu");
  press(Key::Ok);  // Back up settings to card
  draw_top();
  check_golden("backup_menu_saved");
  TEST_ASSERT_TRUE(has_file("/data/backup/settings-20261113-1200.json"));
  press(Key::Back);
  TEST_ASSERT_TRUE(top() == &sh::settings_screen);
}

void test_screen_menu_without_card() {
  H::fs_set_root(nullptr);
  open_backup_menu();
  press(Key::Ok);
  draw_top();
  check_golden("backup_menu_nocard");
  press(Key::Next);
  press(Key::Ok);  // Restore: nothing to restore, stays on the menu
  TEST_ASSERT_TRUE(top() != &sh::settings_screen);
}

void test_screen_restore_with_no_backups_stays_on_menu() {
  open_backup_menu();
  const ui::Screen* menu = top();
  press(Key::Next);
  press(Key::Ok);
  TEST_ASSERT_TRUE(top() == menu);
  draw_top();
  check_golden("backup_menu_none");
}

void test_screen_restore_list_confirm_and_apply() {
  sys::settings::set_int("sleep.idle_s", 600);
  char name[bk::kNameCap];
  TEST_ASSERT_TRUE(bk::create(1794571200, name, sizeof name));
  TEST_ASSERT_TRUE(bk::create(1794571200 - 86400, name, sizeof name));
  sys::settings::set_int("sleep.idle_s", 120);
  open_backup_menu();
  const ui::Screen* menu = top();
  press(Key::Next);
  press(Key::Ok);
  TEST_ASSERT_TRUE(top() != menu);
  draw_top();
  check_golden("backup_list");
  press(Key::Ok);  // confirm dialog for the newest
  draw_top();
  check_golden("backup_confirm");
  press(Key::Back);  // cancel
  TEST_ASSERT_EQUAL(120, sys::settings::get_int("sleep.idle_s"));
  TEST_ASSERT_FALSE(sys::reset::restart_requested());
  press(Key::Ok);
  press(Key::Next);  // Restore
  press(Key::Ok);
  TEST_ASSERT_EQUAL(600, sys::settings::get_int("sleep.idle_s"));
  TEST_ASSERT_TRUE(sys::reset::restart_requested());
  draw_top();
  check_golden("backup_restarting");
}

void test_screen_restore_failure_is_shown_and_applies_nothing() {
  sys::settings::set_int("sleep.idle_s", 120);
  put("/data/backup/settings-20261113-1200.json", "{\"schema\":1,\"kind\":\"shipwright-settings\",\"settings\":{\"nope\":1}}");
  open_backup_menu();
  press(Key::Next);
  press(Key::Ok);
  press(Key::Ok);
  press(Key::Next);
  press(Key::Ok);
  TEST_ASSERT_FALSE(sys::reset::restart_requested());
  TEST_ASSERT_EQUAL(120, sys::settings::get_int("sleep.idle_s"));
  draw_top();
  check_golden("backup_failed");
  press(Key::Back);  // back to the list
  draw_top();
  press(Key::Back);
  press(Key::Back);
  TEST_ASSERT_TRUE(top() == &sh::settings_screen);
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_vectors_file_agrees_with_the_validator);
  RUN_TEST(test_harbor_keep_is_not_restorable_nor_exported);
  RUN_TEST(test_weather_city_index_validates);
  RUN_TEST(test_build_contains_the_city_list);
  RUN_TEST(test_build_without_a_list_on_card_carries_the_five_defaults);
  RUN_TEST(test_restore_applies_the_list_and_clamps_weather_cur);
  RUN_TEST(test_restore_keeps_weather_cur_when_inside_the_list);
  RUN_TEST(test_old_backup_keeps_the_current_list);
  RUN_TEST(test_invalid_lists_are_refused_and_change_nothing);
  RUN_TEST(test_lock_screen_keys_validate);
  RUN_TEST(test_build_saves_whitelisted_settings_and_no_secrets);
  RUN_TEST(test_restore_round_trip_merges_and_leaves_secrets_alone);
  RUN_TEST(test_home_frequent_setting_is_backed_up_and_usage_is_not);
  RUN_TEST(test_stamp_and_create_name);
  RUN_TEST(test_create_without_card_fails_cleanly);
  RUN_TEST(test_list_is_newest_first_capped_and_filtered);
  RUN_TEST(test_restore_by_name);
  RUN_TEST(test_restore_of_a_bad_file_changes_nothing);
  RUN_TEST(test_boot_applies_restore_json_once_and_renames_it);
  RUN_TEST(test_boot_patch_json_with_only_dock_url);
  RUN_TEST(test_boot_rejects_a_bad_file_renames_it_and_notices);
  RUN_TEST(test_boot_rejects_an_oversized_file);
  RUN_TEST(test_boot_without_a_card_or_files_does_nothing);
  RUN_TEST(test_boot_with_unset_clock_still_renames);
  RUN_TEST(test_screen_menu_and_save);
  RUN_TEST(test_screen_menu_without_card);
  RUN_TEST(test_screen_restore_with_no_backups_stays_on_menu);
  RUN_TEST(test_screen_restore_list_confirm_and_apply);
  RUN_TEST(test_screen_restore_failure_is_shown_and_applies_nothing);
  return UNITY_END();
}
