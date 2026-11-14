// Device BLE HAL (plan 3.2, Phase 6B): NimBLE-Arduino as a peripheral with one GATT service (RX write, TX notify).
//  - Security: LE Secure Connections, MITM, bonding; IO capability DisplayOnly, the passkey is the one the screen shows.
//    RX is writable only on an encrypted AND authenticated link; the connection callback fires only once the link is
//    authenticated, and an unauthenticated link is dropped (on a failed pairing at once, otherwise after
//    budget::BLE_AUTH_TIMEOUT_MS, so an unpaired central cannot hold the only connection).
//  - One connection (CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1 and the central / observer roles compiled out in
//    nimble_psram.h). MTU request 512; hal::ble::mtu() is the negotiated ATT MTU.
//  - Advertising: connectable, interval 1000..1200 ms (hal/ble_id.h), restarted after a disconnect, stopped on stop().
//  - Writes are handed to the Rx callback in the NimBLE host task context. The callback must only copy the bytes out
//    (apps/harbor.cpp pushes them into a ring); the RX queue lives there, behind a SPSC ring and atomics.
//  - The host and controller come up in start() and are torn down completely in stop() (deinit with clearAll), so a
//    closed Harbor screen costs no radio and no RAM. Bonds stay in NVS.
//  - Nothing here touches USB, GPIO19/20 or any eFuse (S1, S4).
#include <NimBLEDevice.h>
#include <atomic>
#include <esp_mac.h>
#include <esp_timer.h>
#include <stdio.h>
#include <string.h>

#include "budget.h"
#include "hal/ble.h"
#include "hal/ble_id.h"

namespace hal::ble {
namespace {

constexpr const char* kService = "53484950-0001-4c1d-9e2a-575249474854";
constexpr const char* kRx = "53484950-0002-4c1d-9e2a-575249474854";
constexpr const char* kTx = "53484950-0003-4c1d-9e2a-575249474854";

Rx g_rx = nullptr;
void (*g_conn)(bool) = nullptr;
bool g_started = false;
uint32_t g_passkey = 0;
uint32_t g_adv_ms = 0;
NimBLECharacteristic* g_tx = nullptr;
std::atomic<uint16_t> g_handle{BLE_HS_CONN_HANDLE_NONE};
std::atomic<int> g_mtu{23};
std::atomic<bool> g_authed{false};

esp_timer_handle_t g_auth_timer = nullptr;

void auth_timeout_cb(void*) {
  if (g_authed.load()) return;
  const uint16_t h = g_handle.load();
  NimBLEServer* s = NimBLEDevice::getServer();
  if (h != BLE_HS_CONN_HANDLE_NONE && s) s->disconnect(h);  // onDisconnect restarts advertising
}
void auth_timer_arm() {
  if (!g_auth_timer) {
    esp_timer_create_args_t a = {};
    a.callback = auth_timeout_cb;
    a.name = "ble_auth";
    if (esp_timer_create(&a, &g_auth_timer) != ESP_OK) {
      g_auth_timer = nullptr;
      return;
    }
  }
  esp_timer_stop(g_auth_timer);
  esp_timer_start_once(g_auth_timer, (uint64_t)budget::BLE_AUTH_TIMEOUT_MS * 1000);
}
void auth_timer_cancel() {
  if (g_auth_timer) esp_timer_stop(g_auth_timer);
}

void start_advertising() {
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  if (adv && !adv->isAdvertising()) adv->start();
}

class ServerCb : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer*, NimBLEConnInfo& info) override {
    g_handle.store(info.getConnHandle());
    g_mtu.store(23);
    g_authed.store(false);
    auth_timer_arm();
    // Ask for pairing at once: DisplayOnly + MITM means the peer must type the passkey.
    NimBLEDevice::startSecurity(info.getConnHandle());
  }
  void onDisconnect(NimBLEServer*, NimBLEConnInfo&, int) override {
    auth_timer_cancel();
    const bool was = g_authed.exchange(false);
    g_handle.store(BLE_HS_CONN_HANDLE_NONE);
    g_mtu.store(23);
    if (was && g_conn) g_conn(false);
    if (g_started) start_advertising();
  }
  void onMTUChange(uint16_t mtu, NimBLEConnInfo&) override { g_mtu.store(mtu); }
  uint32_t onPassKeyDisplay() override { return g_passkey; }
  void onConfirmPassKey(NimBLEConnInfo& info, uint32_t) override {
    NimBLEDevice::injectConfirmPasskey(info, false);  // numeric comparison is not offered: DisplayOnly never confirms
  }
  void onAuthenticationComplete(NimBLEConnInfo& info) override {
    if (!info.isEncrypted() || !info.isAuthenticated()) {
      NimBLEServer* s = NimBLEDevice::getServer();
      if (s) s->disconnect(info.getConnHandle());
      return;
    }
    auth_timer_cancel();
    g_mtu.store(info.getMTU());
    if (!g_authed.exchange(true) && g_conn) g_conn(true);
  }
};

class RxCb : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    if (!g_authed.load() || !g_rx) return;
    const NimBLEAttValue& v = c->getValue();
    g_rx(v.data(), v.size());
  }
};

ServerCb g_server_cb;
RxCb g_rx_cb;

}  // namespace

void local_id(char* out, size_t cap) {
  if (cap < 18) {
    if (cap) out[0] = 0;
    return;
  }
  uint8_t m[6] = {0};
  esp_read_mac(m, ESP_MAC_BT);
  snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

uint32_t adv_interval_ms() { return g_started ? g_adv_ms : 0; }

bool start(const char* name, uint32_t passkey, Rx rx, void (*conn)(bool up)) {
  if (g_started) return true;
  g_rx = rx;
  g_conn = conn;
  g_passkey = passkey % 1000000u;
  g_handle.store(BLE_HS_CONN_HANDLE_NONE);
  g_mtu.store(23);
  g_authed.store(false);
  if (!NimBLEDevice::init(name ? name : "Shipwright")) return false;
  NimBLEDevice::setSecurityAuth(true, true, true);  // bonding, MITM, Secure Connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_ONLY);
  NimBLEDevice::setSecurityPasskey(g_passkey);
  NimBLEDevice::setMTU(512);
  NimBLEServer* srv = NimBLEDevice::createServer();
  if (!srv) {
    NimBLEDevice::deinit(true);
    return false;
  }
  srv->setCallbacks(&g_server_cb, false);
  srv->advertiseOnDisconnect(false);  // onDisconnect restarts it, so a stop() cannot race an automatic restart
  NimBLEService* svc = srv->createService(kService);
  NimBLECharacteristic* rxc = svc->createCharacteristic(
      kRx, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::WRITE_AUTHEN);
  rxc->setCallbacks(&g_rx_cb);
  g_tx = svc->createCharacteristic(kTx, NIMBLE_PROPERTY::NOTIFY | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::READ_AUTHEN);
  if (!srv->start()) {
    g_tx = nullptr;
    NimBLEDevice::deinit(true);
    return false;
  }
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  adv->enableScanResponse(true);
  adv->setName(name ? name : "Shipwright");
  adv->addServiceUUID(kService);
  // Units of 0.625 ms: 1000 ms = 1600, 1200 ms = 1920.
  g_adv_ms = kAdvIntervalMinMs;
  adv->setMinInterval((uint16_t)(kAdvIntervalMinMs * 1000 / 625));
  adv->setMaxInterval((uint16_t)(kAdvIntervalMaxMs * 1000 / 625));
  g_started = true;
  if (!adv->start()) {
    g_started = false;
    g_tx = nullptr;
    NimBLEDevice::deinit(true);
    return false;
  }
  return true;
}

bool send(const uint8_t* p, size_t n) {
  if (!g_started || !g_tx || !g_authed.load() || !p || n == 0) return false;
  const uint16_t h = g_handle.load();
  if (h == BLE_HS_CONN_HANDLE_NONE) return false;
  return g_tx->notify(p, n, h);  // false on NimBLE send backpressure: the caller retries from its loop
}

int mtu() { return g_mtu.load(); }

void stop() {
  if (!g_started && !NimBLEDevice::isInitialized()) return;
  g_started = false;
  g_adv_ms = 0;
  auth_timer_cancel();
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  if (adv) adv->stop();
  const bool was = g_authed.exchange(false);
  g_handle.store(BLE_HS_CONN_HANDLE_NONE);
  g_tx = nullptr;
  g_rx = nullptr;
  void (*conn)(bool) = g_conn;
  g_conn = nullptr;
  NimBLEDevice::deinit(true);  // drops any link, deletes the server and services, frees the host and controller
  if (was && conn) conn(false);
}

}  // namespace hal::ble
