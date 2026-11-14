// Drydock simulator entry point (host only). Runs the real screen loop (apps::shell) against the host HAL, so
// `drydock shot|run|os` render exactly what the device firmware would draw (single source of truth).
//
//   sim [host flags]                          prints the version line (Phase 0 smoke)
//   sim shot SHIP [--keys K] [-o out.png]     run SHIP, press keys, write the last frame
//   sim run  SHIP --keys K --out DIR          same, one frame per key token (frame_0000 = after launch)
//   sim os   --keys K --out DIR               whole OS UI from the card, no ship
//   sim sync --sd DIR [--mtu N]               Harbor sync server over stdio (2-byte big-endian length + frame), for the
//                                             contract test (6F); stdout carries frames only, diagnostics go to stderr
//   sim sbm  FILE.sbm                         parse with gfx::sbm and print "W H" (round-trip check for `drydock art`)
// Host flags (before or after the subcommand): --sd DIR --time UNIX --seed N --fixtures FILE|DIR --live --kv FILE
//   --kv-limit N --ota-dir DIR. Without --sd the card is a fresh temp directory holding /ships/<ship>.lua and the
//   art (*.sbm) next to it. Defaults are fixed (time 1700000000, seed 1) so output is byte-identical across runs.
// Keys: up down left right ok back power, hold:KEY, wait:MS, comma separated. Exit: 0 ok, 1 ship error, 2 usage.
#include <math.h>
#include <climits>
#include <filesystem>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unistd.h>
#include <vector>

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}
#include "apps/shell.h"
#include "gfx/png_out.h"
#include "gfx/sbm.h"
#include "gfx/target.h"
#include "hal/ble_id.h"
#include "hal/host/hooks.h"
#include "hal/host/lint.h"
#include "lua/api.h"
#include "lua/ship_screen.h"
#include "sync/server.h"
#include "sys/settings.h"
#include "version.h"

namespace fs = std::filesystem;
namespace sh = apps::shell;

namespace {

int usage() {
  fprintf(stderr,
          "usage: sim [--sd DIR] [--time UNIX] [--seed N] [--fixtures FILE|DIR] [--live] [--kv FILE] [--kv-limit N]\n"
          "           [--ota-dir DIR]\n"
          "       sim shot SHIP [--keys K] [-o out.png]\n"
          "       sim run  SHIP --keys K --out DIR\n"
          "       sim os   --keys K --out DIR\n"
          "       sim sync --sd DIR [--mtu N]\n"
          "       sim sbm  FILE.sbm\n");
  return 2;
}

struct Token {
  enum Kind { Press, Hold, Wait, Tilt } kind;
  uint8_t mask;
  uint32_t ms;
  float roll = 0, pitch = 0;
};

bool key_mask(const std::string& n, uint8_t* m) {
  if (n == "up") *m = hal::input::Prev;
  else if (n == "down") *m = hal::input::Next;
  else if (n == "left") *m = hal::input::Left;
  else if (n == "right") *m = hal::input::Right;
  else if (n == "ok") *m = hal::input::Ok;
  else if (n == "back") *m = hal::input::Back;
  else if (n == "power") *m = hal::input::Power;
  else return false;
  return true;
}

bool parse_keys(const std::string& s, std::vector<Token>* out) {
  size_t i = 0;
  while (i <= s.size()) {
    size_t j = s.find(',', i);
    if (j == std::string::npos) j = s.size();
    std::string t = s.substr(i, j - i);
    i = j + 1;
    if (t.empty()) continue;
    Token tk{Token::Press, 0, 0, 0, 0};
    if (t.compare(0, 5, "wait:") == 0) {
      char* e = nullptr;
      long v = strtol(t.c_str() + 5, &e, 10);
      if (*e || v < 0 || v > 3600000) return false;
      tk = {Token::Wait, 0, (uint32_t)v, 0, 0};
    } else if (t.compare(0, 5, "tilt:") == 0) {
      // tilt:ROLL[,PITCH] in degrees: the scripted device pose. The commas split tokens, so the pitch is given as
      // tilt:ROLL/PITCH.
      char* e = nullptr;
      float roll = strtof(t.c_str() + 5, &e), pitch = 0;
      if (*e == '/') pitch = strtof(e + 1, &e);
      if (*e || roll < -90 || roll > 90 || pitch < -90 || pitch > 90) return false;
      tk = {Token::Tilt, 0, 0, 0, 0};
      tk.roll = roll;
      tk.pitch = pitch;
    } else if (t.compare(0, 5, "hold:") == 0) {
      if (!key_mask(t.substr(5), &tk.mask)) return false;
      tk.kind = Token::Hold;
    } else if (!key_mask(t, &tk.mask)) {
      return false;
    }
    out->push_back(tk);
  }
  return true;
}

// ---- run state ----
std::string g_ship_card;  // card path of the ship under test ("" for `os`)
std::string g_ship_host;  // the path the user gave, substituted into error messages
std::string g_error;
std::string g_cur_error;
size_t g_frames = 0;

void log_sink(void*, const char* line, size_t n) { fprintf(stderr, "ship: %.*s\n", (int)n, line); }

void note_error() {
  if (g_error.empty() && lua::api::active() && lua::api::failed()) g_error = lua::api::error();
}

void step(int n) {
  for (int i = 0; i < n; i++) {
    sh::loop_once();
    hal::power::idle(10);
    note_error();
  }
}

bool write_frame(const std::string& path) {
  static uint8_t logical[gfx::LOGICAL_STRIDE * gfx::H];
  gfx::to_logical(hal::display::fb(), logical);
  if (!gfx::png_write(path.c_str(), logical, gfx::W, gfx::H, gfx::LOGICAL_STRIDE)) {
    fprintf(stderr, "sim: cannot write %s\n", path.c_str());
    return false;
  }
  return true;
}

void apply_token(const Token& t) {
  using hal::host::input_push;
  switch (t.kind) {
    case Token::Press:
      input_push(t.mask, 8);  // 80 ms: a short press, delivered on release
      input_push(0, 5);
      step(14);
      break;
    case Token::Hold:
      input_push(t.mask, 70);  // 700 ms: past the 600 ms hold threshold
      input_push(0, 5);
      step(76);
      break;
    case Token::Wait:
      step((int)((t.ms + 9) / 10));
      break;
    case Token::Tilt: {
      const float r = t.roll * 0.0174532925f, p = t.pitch * 0.0174532925f;
      hal::host::imu_set_accel(sinf(r), cosf(r) * sinf(p), cosf(r) * cosf(p));
      step(60);  // 600 ms: the 25 Hz low-pass settles
      break;
    }
  }
  step(8);  // settle: the redraw after the key
}

bool cp_file(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
  return !ec;
}

int sbm_info(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "sim: cannot read %s\n", path);
    return 1;
  }
  std::vector<uint8_t> b;
  uint8_t buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
  fclose(f);
  gfx::Sbm s;
  if (!gfx::sbm_parse(b.data(), b.size(), &s)) {
    fprintf(stderr, "sim: %s is not a valid .sbm\n", path);
    return 1;
  }
  printf("%d %d\n", s.w, s.h);
  return 0;
}

// `sim sync`: the real hsync::Server on the host HAL, frames over stdin / stdout. Ends at EOF on stdin (a killed client
// leaves its .part behind, exactly as a dropped BLE link does).
hsync::Server* g_sync = nullptr;
void sync_rx(const uint8_t* p, size_t n) { g_sync->on_rx(p, n); }
bool sync_send(void*, const uint8_t* p, size_t n) { return hal::ble::send(p, n); }

int sync_main(int mtu) {
  if (!hal::fs::mounted()) {
    fprintf(stderr, "sim: sync needs --sd DIR with a card directory\n");
    return 2;
  }
  sys::settings::load();
  hal::host::ble_set_streams(stdin, stdout);
  hal::host::ble_set_mtu(mtu);
  hsync::Server srv;
  g_sync = &srv;
  if (!hal::ble::start("Shipwright-SIM0", 0, sync_rx, nullptr)) return 1;
  hal::host::ble_set_connected(true);
  hsync::Config cfg;
  cfg.send = sync_send;
  cfg.mtu = hal::ble::mtu();
  cfg.name = "Shipwright-SIM0";
  char mac[24];
  hal::ble::local_id(mac, sizeof mac);
  cfg.id = mac;
  if (srv.begin(cfg) != hsync::Start::Ok) {
    fprintf(stderr, "sim: sync refused: %s\n", hsync::blocked_reason());
    return 1;
  }
  while (hal::host::ble_pump()) {
    while (srv.pump()) {
    }
  }
  srv.end();
  hal::ble::stop();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::string cmd, ship, keys, out_path, out_dir, sd, fixtures;
  int64_t seed = 1;
  int64_t tm = 1700000000;
  int sync_mtu = 247;
  bool legacy_only = true;
  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    bool has_val = i + 1 < argc;
    if (i == 1 && a[0] != '-') {
      cmd = a;
      legacy_only = false;
      if (cmd == "lint") return drydock::lint_main(argc - 1, argv + 1);
      if (cmd == "sbm") return i + 1 < argc ? sbm_info(argv[i + 1]) : usage();
      if (cmd != "shot" && cmd != "run" && cmd != "os" && cmd != "sync") return usage();
      if (cmd != "os" && cmd != "sync") {
        if (!has_val) return usage();
        ship = argv[++i];
      }
    } else if (!strcmp(a, "--sd") && has_val) {
      sd = argv[++i];
      hal::host::fs_set_root(sd.c_str());
    } else if (!strcmp(a, "--time") && has_val) {
      tm = strtoll(argv[++i], nullptr, 10);
    } else if (!strcmp(a, "--seed") && has_val) {
      seed = strtoll(argv[++i], nullptr, 10);
    } else if (!strcmp(a, "--fixtures") && has_val) {
      fixtures = argv[++i];
    } else if (!strcmp(a, "--live")) {
      hal::host::net_set_live(true);
      hal::host::net_assume_joined(true);
    } else if (!strcmp(a, "--kv") && has_val) {
      hal::host::kv_set_file(argv[++i]);
    } else if (!strcmp(a, "--kv-limit") && has_val) {
      hal::host::kv_set_limit(atoi(argv[++i]));
    } else if (!strcmp(a, "--ota-dir") && has_val) {
      hal::host::ota_set_dir(argv[++i]);
    } else if (!strcmp(a, "--mtu") && has_val) {
      sync_mtu = atoi(argv[++i]);
    } else if (!strcmp(a, "--keys") && has_val) {
      keys = argv[++i];
    } else if (!strcmp(a, "-o") && has_val) {
      out_path = argv[++i];
    } else if (!strcmp(a, "--out") && has_val) {
      out_dir = argv[++i];
    } else {
      return usage();
    }
  }
  hal::clock::set(tm);
  if (!fixtures.empty()) {
    std::error_code ec;
    if (fs::is_directory(fixtures, ec)) fixtures += "/fixtures.json";
    if (!hal::host::net_load_fixtures(fixtures.c_str())) {
      fprintf(stderr, "sim: cannot load fixtures %s\n", fixtures.c_str());
      return 1;
    }
    hal::host::net_assume_joined(true);
  }

  if (legacy_only) {
    hal::fs::mount();
    printf("shipwright sim %s (%s) time=%lld sd=%s\n", version::VERSION, version::BOARD_TAG,
           (long long)hal::clock::now(), hal::fs::mounted() ? "mounted" : "none");
    return 0;
  }

  if (cmd == "sync") {
    if (sync_mtu < hsync::kMtuMin || sync_mtu > hsync::kMtuMax) return usage();
    hal::fs::mount();
    return sync_main(sync_mtu);
  }

  std::vector<Token> toks;
  if (!parse_keys(keys, &toks)) {
    fprintf(stderr, "sim: bad --keys \"%s\" (up down left right ok back power, hold:KEY, wait:MS, tilt:ROLL[/PITCH])\n", keys.c_str());
    return 2;
  }
  if (cmd == "shot" && out_path.empty()) out_path = fs::path(ship).stem().string() + ".png";
  if (cmd != "shot" && out_dir.empty()) {
    fprintf(stderr, "sim: %s needs --out DIR\n", cmd.c_str());
    return 2;
  }

  // The card: the user's --sd, or a fresh temp dir.
  std::string tmp;
  if (sd.empty()) {
    const char* base = getenv("TMPDIR");
    std::string t = std::string(base && *base ? base : "/tmp") + "/drydock_XXXXXX";
    std::vector<char> buf(t.begin(), t.end());
    buf.push_back(0);
    if (!mkdtemp(buf.data())) {
      fprintf(stderr, "sim: cannot create a temp card\n");
      return 1;
    }
    tmp = buf.data();
    sd = tmp;
    hal::host::fs_set_root(sd.c_str());
  }
  int rc = 0;
  if (cmd != "os") {
    std::error_code ec;
    if (!fs::is_regular_file(ship, ec)) {
      fprintf(stderr, "sim: no such ship %s\n", ship.c_str());
      rc = 2;
    } else {
      fs::create_directories(fs::path(sd) / "ships", ec);
      const fs::path src(ship);
      g_ship_host = ship;
      g_ship_card = "/ships/" + src.filename().string();
      cp_file(src, fs::path(sd) / "ships" / src.filename());
      // Art and other files next to the ship: ui.picture and @icon resolve beside the ship.
      for (auto& e : fs::directory_iterator(src.parent_path().empty() ? fs::path(".") : src.parent_path(), ec))
        if (e.is_regular_file() && e.path().extension() == ".sbm")
          cp_file(e.path(), fs::path(sd) / "ships" / e.path().filename());
      // The device keeps art in /ships/art (ui.picture, @icon): copy <ship dir>/art/*.sbm there.
      const fs::path art_src = (src.parent_path().empty() ? fs::path(".") : src.parent_path()) / "art";
      if (fs::is_directory(art_src, ec)) {
        fs::create_directories(fs::path(sd) / "ships" / "art", ec);
        for (auto& e : fs::directory_iterator(art_src, ec))
          if (e.is_regular_file() && e.path().extension() == ".sbm")
            cp_file(e.path(), fs::path(sd) / "ships" / "art" / e.path().filename());
      }
    }
  }

  if (rc == 0) {
    if (!out_dir.empty()) {
      std::error_code ec;
      fs::create_directories(out_dir, ec);
    }
    hal::fs::mount();
    lua::api::set_log_sink(log_sink, nullptr);
    lua::api::set_seed(seed);  // before the ship opens: launch() may already draw random numbers
    sh::boot();
    sys::settings::set_int("sleep.idle_s", 0);  // a long wait: must not fall asleep
    if (cmd != "os") {
      lua::ship_screen::set_ship(g_ship_card.c_str());
      sh::push(&lua::ship_screen::screen);
    }
    step(12);
    char name[32];
    if (cmd == "run" || cmd == "os") {
      snprintf(name, sizeof name, "/frame_%04zu.png", g_frames++);
      if (!write_frame(out_dir + name)) rc = 1;
    }
    for (size_t i = 0; i < toks.size() && rc == 0; i++) {
      apply_token(toks[i]);
      if (cmd == "run" || cmd == "os") {
        snprintf(name, sizeof name, "/frame_%04zu.png", g_frames++);
        if (!write_frame(out_dir + name)) rc = 1;
      }
    }
    if (cmd == "shot" && !write_frame(out_path)) rc = 1;
    if (rc == 0 && !g_error.empty()) {
      // Chunk names carry the card path; show the path the user typed.
      std::string e = g_error;
      size_t p = e.find(g_ship_card);
      if (p != std::string::npos) e.replace(p, g_ship_card.size(), g_ship_host);
      fprintf(stderr, "%s\n", e.c_str());
      rc = 1;
    }
    lua::ship_screen::reset();
  }
  if (!tmp.empty()) {
    std::error_code ec;
    fs::remove_all(tmp, ec);
  }
  return rc;
}
