// Device kv HAL: string values in the default NVS partition (shared 20 KB: namespaces sw, sw_disp, sw_sec).
// set() returns false when NVS is full (ESP_ERR_NVS_NOT_ENOUGH_SPACE / NO_FREE_PAGES).
#include <nvs.h>
#include <nvs_flash.h>
#include <string.h>

#include "hal/kv.h"

namespace {
bool open_ns(const char* ns, nvs_open_mode_t mode, nvs_handle_t* h) {
  if (!ns || !*ns || strlen(ns) > 15) return false;
  return nvs_open(ns, mode, h) == ESP_OK;
}
}  // namespace

namespace hal::kv {
bool get(const char* ns, const char* key, char* out, size_t cap) {
  if (!key || !out || cap == 0) return false;
  nvs_handle_t h;
  if (!open_ns(ns, NVS_READONLY, &h)) return false;
  size_t len = cap;
  const esp_err_t e = nvs_get_str(h, key, out, &len);
  nvs_close(h);
  if (e != ESP_OK) {
    out[0] = 0;
    return false;
  }
  return true;
}

bool set(const char* ns, const char* key, const char* val) {
  if (!key || !val || strlen(key) > 15) return false;
  nvs_handle_t h;
  if (!open_ns(ns, NVS_READWRITE, &h)) return false;
  esp_err_t e = nvs_set_str(h, key, val);
  if (e == ESP_OK) e = nvs_commit(h);
  nvs_close(h);
  return e == ESP_OK;
}

bool del(const char* ns, const char* key) {
  if (!key) return false;
  nvs_handle_t h;
  if (!open_ns(ns, NVS_READWRITE, &h)) return false;
  esp_err_t e = nvs_erase_key(h, key);
  if (e == ESP_OK) e = nvs_commit(h);
  nvs_close(h);
  return e == ESP_OK;
}

int keys(const char* ns, char out[][16], int max) {
  if (!ns || !out || max <= 0) return 0;
  int n = 0;
  nvs_iterator_t it = nullptr;
  esp_err_t e = nvs_entry_find("nvs", ns, NVS_TYPE_STR, &it);
  while (e == ESP_OK && it != nullptr && n < max) {
    nvs_entry_info_t info;
    nvs_entry_info(it, &info);
    strncpy(out[n], info.key, 15);
    out[n][15] = 0;
    n++;
    e = nvs_entry_next(&it);
  }
  if (it) nvs_release_iterator(it);
  return n;
}

int free_entries() {
  nvs_stats_t st;
  if (nvs_get_stats(nullptr, &st) != ESP_OK) return 0;
  return (int)st.free_entries;
}
}  // namespace hal::kv
