// Wi-Fi transfer HTTP glue (plan 2.10): Arduino WebServer on port 80 + mDNS "shipwright.local". All decisions (PIN,
// lockout, paths, .part uploads) live in sys::transfer::Logic; this file only maps requests onto it.
//   GET  /                         the embedded page (static, the only request without a PIN)
//   GET  /api/list?pin&dir         JSON listing
//   GET  /api/get?pin&path         download
//   POST /api/up?pin&dir           multipart upload, the file part streams to <name>.part, renamed at the end
//   POST /api/del?pin&path         delete one file
// Every /api request carries the PIN in the query; a wrong one is answered 401 and counts toward the lockout (429).
#include <Arduino.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_random.h>

#include <new>

#include "budget.h"
#include "hal/fs.h"
#include "hal/power.h"
#include "sys/transfer_http.h"
#include "sys/watchdog.h"

namespace sys {
namespace transfer_http {
namespace {

WebServer* g_srv = nullptr;
transfer::Logic* g_logic = nullptr;
bool g_mdns = false;

// State of the upload in flight (the upload callback runs before the request handler).
struct UpState {
  bool started = false;
  transfer::Auth auth = transfer::Auth::BadPin;
  transfer::Up res = transfer::Up::Ok;
  bool failed = false;
} g_up;

void reply(int code, const char* type, const char* body) {
  g_srv->sendHeader("Cache-Control", "no-store");
  g_srv->send(code, type, body);
}

// Checks the PIN of a request; sends the error reply and returns false when it is not Ok.
bool gate(transfer::Auth a) {
  if (a == transfer::Auth::Ok) return true;
  if (a == transfer::Auth::Locked) reply(429, "text/plain", "Locked: too many wrong PINs");
  else reply(401, "text/plain", "Wrong PIN");
  return false;
}
uint32_t g_requests = 0;

bool gate_request() {
  g_requests++;
  const String p = g_srv->arg("pin");
  return gate(g_logic->check(p.c_str()));
}

void on_root() {
  g_requests++;
  g_srv->sendHeader("Cache-Control", "no-store");
  g_srv->send_P(200, "text/html; charset=utf-8", transfer::page_html(), transfer::page_html_size());
}

void on_list() {
  if (!gate_request()) return;
  std::string j;
  const String dir = g_srv->arg("dir");
  if (!g_logic->list_json(dir.c_str(), j)) {
    reply(400, "text/plain", "Bad folder");
    return;
  }
  reply(200, "application/json", j.c_str());
}

void on_get() {
  if (!gate_request()) return;
  const String path = g_srv->arg("path");
  uint32_t size = 0;
  hal::fs::File* f = g_logic->download_open(path.c_str(), &size);
  if (!f) {
    reply(404, "text/plain", "Not found");
    return;
  }
  size_t cap = budget::TRANSFER_CHUNK;  // part of budget::TRANSFER_IO_BUFFER (64 KB), kept small: the socket is the bottleneck
  uint8_t* buf = (uint8_t*)hal::power::psram_alloc(cap);
  if (!buf) {
    cap = 4096;
    buf = (uint8_t*)malloc(cap);
  }
  if (!buf) {
    hal::fs::close(f);
    reply(500, "text/plain", "Out of memory");
    return;
  }
  char disp[160];
  snprintf(disp, sizeof disp, "attachment; filename=\"%s\"", transfer::base_name(path.c_str()));
  g_srv->sendHeader("Content-Disposition", disp);
  g_srv->sendHeader("Cache-Control", "no-store");
  g_srv->setContentLength(size);
  g_srv->send(200, "application/octet-stream", "");
  WiFiClient c = g_srv->client();
  uint32_t left = size;
  bool ok = true;
  while (left && c.connected()) {
    const size_t want = left < cap ? left : cap;
    const size_t n = hal::fs::read(f, buf, want);
    if (n == 0) {
      ok = false;
      break;
    }
    size_t off = 0;
    uint32_t stall = millis();
    while (off < n && c.connected()) {
      const size_t w = c.write(buf + off, n - off);
      if (w == 0) {
        if (millis() - stall > 10000) break;
        delay(2);
        continue;
      }
      off += w;
      stall = millis();
    }
    if (off < n) {
      ok = false;
      break;
    }
    left -= (uint32_t)n;
    sys::watchdog::feed();
  }
  hal::fs::close(f);
  hal::power::psram_free_block(buf);  // heap_caps_free also frees the malloc'd fallback block
  if (ok && left == 0) g_logic->count_file();
}

void on_del() {
  if (!gate_request()) return;
  const String path = g_srv->arg("path");
  if (!g_logic->remove_file(path.c_str())) {
    reply(400, "text/plain", "Could not delete (files in Books and Ships only)");
    return;
  }
  reply(200, "text/plain", "ok");
}

void on_up_done() {
  if (!g_up.started) {  // a request with no file part
    if (!gate_request()) return;
    reply(400, "text/plain", "No file");
    return;
  }
  if (!gate(g_up.auth)) {
  } else if (g_up.failed) {
    switch (g_up.res) {
      case transfer::Up::BadName: reply(400, "text/plain", "That file name is not allowed"); break;
      case transfer::Up::BadDir: reply(400, "text/plain", "Uploads go in Books or Ships"); break;
      case transfer::Up::NoSpace: reply(507, "text/plain", "The card is full"); break;
      case transfer::Up::Busy: reply(503, "text/plain", "Another upload is running"); break;
      default: reply(500, "text/plain", "Could not write the file"); break;
    }
  } else {
    reply(200, "text/plain", "ok");
  }
  g_up = UpState();
}

void on_up_data() {
  HTTPUpload& u = g_srv->upload();
  switch (u.status) {
    case UPLOAD_FILE_START: {
      g_up = UpState();
      g_up.started = true;
      const String pin = g_srv->arg("pin");
      g_up.auth = g_logic->check(pin.c_str());
      if (g_up.auth != transfer::Auth::Ok) return;
      const String dir = g_srv->arg("dir");
      g_up.res = g_logic->upload_begin(dir.c_str(), u.filename.c_str(), g_srv->clientContentLength());
      g_up.failed = g_up.res != transfer::Up::Ok;
      break;
    }
    case UPLOAD_FILE_WRITE:
      if (g_up.auth == transfer::Auth::Ok && !g_up.failed && !g_logic->upload_write(u.buf, u.currentSize)) {
        g_up.failed = true;
        g_up.res = transfer::Up::IoError;
      }
      sys::watchdog::feed();
      break;
    case UPLOAD_FILE_END:
      if (g_up.auth == transfer::Auth::Ok && !g_up.failed) {
        g_up.res = g_logic->upload_end();
        g_up.failed = g_up.res != transfer::Up::Ok;
      }
      break;
    case UPLOAD_FILE_ABORTED:
      g_logic->upload_abort();
      g_up.failed = true;
      break;
  }
}

}  // namespace

bool start(transfer::Logic* logic) {
  if (g_srv) stop();
  g_logic = logic;
  g_srv = new (std::nothrow) WebServer(80);
  if (!g_srv) return false;
  g_srv->on("/", HTTP_GET, on_root);
  g_srv->on("/api/list", HTTP_GET, on_list);
  g_srv->on("/api/get", HTTP_GET, on_get);
  g_srv->on("/api/del", HTTP_POST, on_del);
  g_srv->on("/api/up", HTTP_POST, on_up_done, on_up_data);
  g_srv->onNotFound([] { reply(404, "text/plain", "Not found"); });
  g_srv->begin();
  g_mdns = MDNS.begin("shipwright");  // a failed mDNS still leaves the IP address usable
  if (g_mdns) MDNS.addService("http", "tcp", 80);
  g_up = UpState();
  return true;
}

void poll() {
  if (g_srv) g_srv->handleClient();
}

void stop() {
  if (g_logic) g_logic->upload_abort();
  if (g_srv) {
    g_srv->stop();
    delete g_srv;
    g_srv = nullptr;
  }
  if (g_mdns) {
    MDNS.end();
    g_mdns = false;
  }
  g_logic = nullptr;
}

bool running() { return g_srv != nullptr; }
uint32_t requests() { return g_requests; }

void local_ip(char* out, size_t cap) {
  if (!cap) return;
  out[0] = 0;
  if (WiFi.status() != WL_CONNECTED) return;
  snprintf(out, cap, "%s", WiFi.localIP().toString().c_str());
}

uint32_t random32() { return esp_random(); }

}  // namespace transfer_http
}  // namespace sys
