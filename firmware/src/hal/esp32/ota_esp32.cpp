// Device OTA HAL. This file is the ONLY place that may write flash (S2). Every target is resolved through the
// partition API and its type and subtype are asserted before each write or erase: app writes go only to an
// ota_0/ota_1 app partition that is not the running one (esp_ota_get_next_update_partition), otadata writes only to
// the data/ota partition, in 0x1000 sectors, as erase + write + read back + compare (S7).
#include <esp_ota_ops.h>
#include <initializer_list>
#include <esp_partition.h>
#include <esp_task_wdt.h>
#include <string.h>

#include "hal/esp32/ota_flow.h"
#include "hal/ota.h"

namespace {
constexpr uint32_t kSector = 0x1000;
constexpr uint32_t kEntry = 32;

static_assert(hal::ota_flow::kSequentialWrites == OTA_WITH_SEQUENTIAL_WRITES, "ota_flow constant out of sync");

esp_ota_handle_t g_handle = 0;
bool g_open = false;
const esp_partition_t* g_target = nullptr;

bool is_ota_app(const esp_partition_t* p) {
  return p && p->type == ESP_PARTITION_TYPE_APP &&
         (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 || p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1);
}

// Resolve a Bank back to the partition table entry; offset and size must match exactly.
const esp_partition_t* resolve(const hal::ota::Bank& b) {
  for (esp_partition_subtype_t st : {ESP_PARTITION_SUBTYPE_APP_OTA_0, ESP_PARTITION_SUBTYPE_APP_OTA_1}) {
    const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, st, nullptr);
    if (is_ota_app(p) && p->address == b.offset && p->size == b.size) return p;
  }
  return nullptr;
}

const esp_partition_t* otadata_part() {
  const esp_partition_t* p =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  if (!p || p->type != ESP_PARTITION_TYPE_DATA || p->subtype != ESP_PARTITION_SUBTYPE_DATA_OTA ||
      p->size < 2 * kSector)
    return nullptr;
  return p;
}

// Adapter for ota_flow: open without a whole-bank erase, write one sector at a time, feed the task watchdog.
struct FlowApi {
  const esp_partition_t* part;
  bool open(uint32_t size) { return esp_ota_begin(part, size, &g_handle) == ESP_OK; }
  bool write(const uint8_t* p, size_t n) { return esp_ota_write(g_handle, p, n) == ESP_OK; }
  void feed_wdt() { (void)esp_task_wdt_reset(); }  // ESP_ERR_NOT_FOUND when this task is not subscribed: harmless
};
}  // namespace

namespace hal::ota {
int banks(Bank out[2]) {
  const esp_partition_t* run = esp_ota_get_running_partition();
  int n = 0;
  for (esp_partition_subtype_t st : {ESP_PARTITION_SUBTYPE_APP_OTA_0, ESP_PARTITION_SUBTYPE_APP_OTA_1}) {
    const esp_partition_t* p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, st, nullptr);
    if (!is_ota_app(p)) continue;
    Bank& b = out[n++];
    memset(&b, 0, sizeof b);
    strncpy(b.label, p->label, sizeof b.label - 1);
    b.offset = p->address;
    b.size = p->size;
    b.running = (p == run);
  }
  return n;
}

bool read(const Bank& b, uint32_t off, uint8_t* p, size_t n) {
  const esp_partition_t* part = resolve(b);
  if (!part || !p || off > part->size || n > part->size - off) return false;
  return esp_partition_read(part, off, p, n) == ESP_OK;
}

bool begin(const Bank& target) {
  if (g_open) return false;
  const esp_partition_t* part = resolve(target);
  if (!part || !is_ota_app(part)) return false;
  // Only the partition the IDF would pick for an update (the one not running) may be written.
  if (part != esp_ota_get_next_update_partition(nullptr) || part == esp_ota_get_running_partition()) return false;
  FlowApi api{part};
  if (!ota_flow::open_bank(api)) return false;
  g_open = true;
  g_target = part;
  return true;
}

bool write(const uint8_t* p, size_t n) {
  if (!g_open || !is_ota_app(g_target) || !p) return false;
  FlowApi api{g_target};
  return ota_flow::write_chunked(api, p, n);
}

bool end() {
  if (!g_open) return false;
  g_open = false;
  g_target = nullptr;
  // Validates the image header and digest; does NOT touch otadata (selection is sys/bootcommit via otadata_write).
  return esp_ota_end(g_handle) == ESP_OK;
}

bool otadata_read(uint8_t sectors[2][32]) {
  const esp_partition_t* part = otadata_part();
  if (!part || !sectors) return false;
  for (int i = 0; i < 2; i++)
    if (esp_partition_read(part, (size_t)i * kSector, sectors[i], kEntry) != ESP_OK) return false;
  return true;
}

bool otadata_write(int sector, const uint8_t entry[32]) {
  const esp_partition_t* part = otadata_part();
  if (!part || !entry || (sector != 0 && sector != 1)) return false;
  const size_t off = (size_t)sector * kSector;
  if (esp_partition_erase_range(part, off, kSector) != ESP_OK) return false;
  if (esp_partition_write(part, off, entry, kEntry) != ESP_OK) return false;
  uint8_t back[kEntry];
  if (esp_partition_read(part, off, back, kEntry) != ESP_OK) return false;
  return memcmp(back, entry, kEntry) == 0;
}

bool mark_valid() { return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK; }
}  // namespace hal::ota
