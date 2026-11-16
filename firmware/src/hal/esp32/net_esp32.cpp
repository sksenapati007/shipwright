// Device net HAL (plan 2.4, 1.7): Arduino WiFi (STA), HTTPClient over NetworkClientSecure with the built-in CA
// bundle (certificates are always validated: the insecure mode of NetworkClientSecure is never used). Identity
// encoding only, up to 5 redirects followed by hand (the watchdog is fed between hops), the body is streamed to the
// sink. One HTTP request at a time.
//
// Power: while connected the radio uses modem sleep (WIFI_PS_MIN_MODEM: the modem sleeps between beacons, DTIM 1,
// small latency cost, biggest saving that keeps HTTP and mDNS reliable) and TX power is capped at 11 dBm
// (WIFI_POWER_11dBm: plenty for a room-sized link, lower peak current on the battery and less brownout risk).
#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <esp_sntp.h>
#include <string.h>
#include <time.h>

#include <new>

#include "hal/clock.h"
#include "sys/log.h"
#include "hal/net.h"
#include "net/http_util.h"
#include "sys/perf.h"
#include "sys/watchdog.h"

// The CA bundle the Arduino libs embed (Mozilla roots, ESP-IDF cert bundle format).
extern const uint8_t ca_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t ca_bundle_end[] asm("_binary_x509_crt_bundle_end");

namespace hal::net {
namespace {
bool g_on = false;
bool g_busy = false;  // one HTTP request at a time

constexpr int kErrBadArg = -1;
constexpr int kErrConnect = -2;
constexpr int kErrTooBig = -3;
constexpr int kErrAborted = -4;
constexpr int kErrBusy = -5;
constexpr int kErrRead = -6;
constexpr int kErrRedirect = -7;  // too many hops, bad Location or a TLS downgrade
}  // namespace

// Wi-Fi disconnects, recorded on the Wi-Fi event task and written to /log.txt from the main loop (joined() runs there
// on every top-bar draw): SD access stays on one task. On-device session 1: the link dropped during GitHub fetches.
volatile uint8_t g_drop_reason = 0;
volatile uint32_t g_drop_ms = 0, g_drop_heap = 0, g_drop_largest = 0;
volatile uint16_t g_drops = 0;
uint16_t g_drops_logged = 0;
bool g_handler = false;

void on_wifi_event(arduino_event_id_t ev, arduino_event_info_t info) {
  if (ev != ARDUINO_EVENT_WIFI_STA_DISCONNECTED) return;
  g_drop_reason = info.wifi_sta_disconnected.reason;
  g_drop_ms = millis();
  g_drop_heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  g_drop_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
  g_drops = g_drops + 1;
}

void log_drops() {
  if (g_drops == g_drops_logged) return;
  g_drops_logged = g_drops;
  SW_LOG("wifi: disconnected, reason %u, at %lu ms, internal heap %lu (largest %lu), drops %u", (unsigned)g_drop_reason,
         (unsigned long)g_drop_ms, (unsigned long)g_drop_heap, (unsigned long)g_drop_largest, (unsigned)g_drops);
}

bool wifi_on() {
  if (g_on) return true;
  if (!g_handler) {
    g_handler = true;
    WiFi.onEvent(on_wifi_event);
  }
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  if (!WiFi.mode(WIFI_STA)) return false;
  WiFi.disconnect(false, false);
  WiFi.setTxPower(WIFI_POWER_11dBm);
  g_on = true;
  return true;
}

void wifi_off() {
  if (!g_on) return;
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  g_on = false;
}

int scan(Ap* out, int max) {
  if (!g_on || !out || max <= 0) return 0;
  int n = WiFi.scanNetworks(false, false);
  if (n < 0) {
    WiFi.scanDelete();
    return 0;
  }
  // The driver returns strongest first already; keep that and cap at max.
  int k = 0;
  for (int i = 0; i < n && k < max; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0 || s.length() > 32) continue;  // hidden or invalid
    strncpy(out[k].ssid, s.c_str(), 32);
    out[k].ssid[32] = 0;
    out[k].rssi = (int8_t)WiFi.RSSI(i);
    out[k].open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    k++;
  }
  WiFi.scanDelete();
  return k;
}

bool join(const char* ssid, const char* psk, uint32_t timeout_ms) {
  if (!g_on || !ssid || !ssid[0]) return false;
  WiFi.disconnect(false, false);
  WiFi.begin(ssid, (psk && psk[0]) ? psk : nullptr);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() - t0 >= timeout_ms || WiFi.status() == WL_CONNECT_FAILED || WiFi.status() == WL_NO_SSID_AVAIL) {
      WiFi.disconnect(false, false);
      return false;
    }
    delay(50);
    sys::watchdog::feed();  // the app task has a 30 s task watchdog
  }
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);  // modem sleep while connected (see the header comment)
  // Once joined, let the driver heal a short drop (a missed beacon during a long TLS transfer) by itself. Before
  // this, any drop was final until the next app joined again, and the Wi-Fi icon disappeared (session 1).
  WiFi.setAutoReconnect(true);
  SW_LOG("wifi: joined, rssi %d, internal heap %lu", (int)WiFi.RSSI(), (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
  return true;
}

bool joined() {
  log_drops();
  return g_on && WiFi.status() == WL_CONNECTED;
}

// True when both URLs name the same host (case-insensitive; port and userinfo included in the comparison).
static bool same_origin_host(const char* a, const char* b) {
  auto auth = [](const char* u, size_t* n) {
    const char* p = strstr(u, "://");
    p = p ? p + 3 : u;
    size_t k = strcspn(p, "/?#");
    *n = k;
    return p;
  };
  size_t na, nb;
  const char* pa = auth(a, &na);
  const char* pb = auth(b, &nb);
  return na == nb && strncasecmp(pa, pb, na) == 0;
}

int http(const Req& r, Sink sink, void* ctx, size_t max_bytes) {
  sys::perf::Boost boost;  // TLS handshake and transfer run at 240 MHz
  if (!r.url || !::net::is_http_url(r.url)) return kErrBadArg;
  if (!joined()) return kErrConnect;
  if (g_busy) return kErrBusy;
  g_busy = true;

  const char* method = r.method ? r.method : "GET";
  char url[::net::kMaxUrl + 1];
  if (strlen(r.url) > ::net::kMaxUrl) {
    g_busy = false;
    return kErrBadArg;
  }
  strcpy(url, r.url);
  const uint8_t* body = r.body;
  size_t body_len = r.body_len;
  int result = kErrConnect;
  // Watchdog budget: HTTPClient blocks inside sendRequest (connect + TLS handshake + headers) where we cannot feed:
  // 3 s + 3 s + 3 s = 9 s per hop. Hops are followed by hand with a feed before each one, so the 30 s task watchdog
  // never sees more than one hop plus DNS at a time.
  for (int hops = 0;; hops++) {
    sys::watchdog::feed();
    const bool tls = strncasecmp(url, "https://", 8) == 0;
    NetworkClientSecure* sec = nullptr;
    NetworkClient* plain = nullptr;
    HTTPClient* h = new (std::nothrow) HTTPClient();
    if (tls) sec = new (std::nothrow) NetworkClientSecure();
    else plain = new (std::nothrow) NetworkClient();
    bool follow = false;
    result = kErrConnect;
    char next[::net::kMaxUrl + 1];
    if (h && (sec || plain)) {
      if (sec) sec->setCACertBundle(ca_bundle_start, (size_t)(ca_bundle_end - ca_bundle_start));
      sec ? h->begin(*sec, url) : h->begin(*plain, url);
      // 8 s each (was 3 s): a TLS handshake with a long chain (e.g. Wikipedia) at 240 MHz could pass 3 s and showed
      // as "Network error" in the browser (on-device report). 8 + 8 + 8 s per hop stays under the 30 s task watchdog,
      // which is fed before every hop.
      if (sec) sec->setHandshakeTimeout(8);
      h->setConnectTimeout(8000);
      h->setTimeout(8000);
      h->useHTTP10(true);  // no chunked bodies: the stream is the body
      h->setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
      static const char* kCollect[] = {"Location"};
      h->collectHeaders(kCollect, 1);
      h->setUserAgent("Shipwright/1");
      h->addHeader("Accept-Encoding", "identity");
      const bool same_host = same_origin_host(r.url, url);
      // Every slot is checked: a GET leaves hdr[0] (Content-Type) empty and puts Authorization in hdr[1]. Stopping
      // at the first empty slot dropped the token (on-device: GitHub answered 422 to an anonymous @me search).
      for (int i = 0; i < 6; i++) {
        if (!r.hdr[i]) continue;
        const char* colon = strchr(r.hdr[i], ':');
        if (!colon) continue;
        // Security: Authorization and any other credential header go to the host that was asked for, never to the
        // host a redirect points at. Only Content-Type follows a cross-host hop.
        if (!same_host && strncasecmp(r.hdr[i], "Content-Type:", 13) != 0) continue;
        String name(r.hdr[i]);
        name.remove(colon - r.hdr[i]);
        const char* v = colon + 1;
        while (*v == ' ') v++;
        h->addHeader(name, v);
      }
      int code = body ? h->sendRequest(method, const_cast<uint8_t*>(body), body_len) : h->sendRequest(method);
      if (code <= 0) {
        result = kErrConnect;
      } else if (::net::is_redirect_status(code) && h->hasHeader("Location")) {
        const String loc = h->header("Location");
        const ::net::Hop hop = ::net::next_hop(url, loc.c_str(), hops, next, sizeof next);
        if (hop == ::net::Hop::Ok) {
          follow = true;
          if (!::net::redirect_keeps_method(code)) {
            method = "GET";
            body = nullptr;
            body_len = 0;
          }
        } else {
          result = kErrRedirect;  // too many hops, bad Location, or an https -> http downgrade
        }
      } else {
        int len = h->getSize();  // -1 when unknown
        if (len >= 0 && (size_t)len > max_bytes) {
          result = kErrTooBig;
        } else {
          NetworkClient* s = h->getStreamPtr();
          uint8_t buf[1024];
          size_t total = 0;
          uint32_t last = millis();
          result = code;
          while (s && (h->connected() || s->available()) && (len < 0 || (size_t)len > total)) {
            int avail = s->available();
            if (avail <= 0) {
              sys::watchdog::feed();
              if (millis() - last > 15000) {
                result = kErrRead;
                break;
              }
              delay(5);
              continue;
            }
            int n = s->readBytes(buf, avail < (int)sizeof buf ? avail : (int)sizeof buf);
            if (n <= 0) continue;
            last = millis();
            total += (size_t)n;
            if (total > max_bytes) {
              result = kErrTooBig;
              break;
            }
            if (sink && !sink(ctx, buf, (size_t)n)) {
              result = kErrAborted;
              break;
            }
          }
          if (result == code && len >= 0 && total < (size_t)len) result = kErrRead;
        }
      }
      h->end();
    }
    if (result < 0) {
      // Host only: a path or query can carry a token. The TLS error explains a handshake or certificate failure.
      char host[64] = "";
      const char* hs = strstr(url, "://");
      if (hs) {
        hs += 3;
        size_t n = strcspn(hs, "/?#:");
        if (n >= sizeof host) n = sizeof host - 1;
        memcpy(host, hs, n);
        host[n] = 0;
      }
      char tls_err[64] = "";
      if (sec) sec->lastError(tls_err, sizeof tls_err);
      SW_LOG("http: %s failed, error %d, hop %d, tls '%s', internal heap %lu", host, result, hops, tls_err,
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    }
    delete h;
    delete sec;
    delete plain;
    if (!follow) break;
    strcpy(url, next);
  }
  g_busy = false;
  return result;
}

bool ntp(uint32_t timeout_ms) {
  if (!joined()) return false;
  configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
  uint32_t t0 = millis();
  while (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED) {
    if (millis() - t0 >= timeout_ms) return false;
    delay(50);
    sys::watchdog::feed();
  }
  time_t now = time(nullptr);
  if (now < 1700000000) return false;
  return hal::clock::set((int64_t)now);
}
}  // namespace hal::net
