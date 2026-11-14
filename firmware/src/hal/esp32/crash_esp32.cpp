// Device core dump access, READ ONLY (S2: no partition write or erase here). The Arduino core's IDF writes a dump to
// the "coredump" data partition on a panic; at the next boot this reads the dump's summary through the public
// esp_core_dump_* API and fingerprints the image from its last bytes (size + trailing checksum area).
// esp_core_dump_image_erase() is deliberately never called: a dump is reported once (id kept in NVS) and left in place.
#include <esp_core_dump.h>
#include <esp_partition.h>
#include <string.h>

#include "sys/crash.h"

namespace sys::crash {

namespace {
bool locate(size_t* addr, size_t* size) {
  if (esp_core_dump_image_check() != ESP_OK) return false;  // no dump, or its checksum is bad
  return esp_core_dump_image_get(addr, size) == ESP_OK && *size > 0;
}
}  // namespace

bool dump_present(uint64_t* id) {
  size_t addr = 0, size = 0;
  if (!locate(&addr, &size)) return false;
  const esp_partition_t* part =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
  if (!part || addr < part->address) return false;
  // FNV-1a over the last 64 bytes of the image (they hold the CRC32 of the whole image) and its size.
  uint8_t tail[64];
  size_t n = size < sizeof tail ? size : sizeof tail;
  const size_t off = addr - part->address + size - n;
  if (esp_partition_read(part, off, tail, n) != ESP_OK) return false;
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < n; i++) h = (h ^ tail[i]) * 1099511628211ull;
  h = (h ^ (uint64_t)size) * 1099511628211ull;
  if (id) *id = h ? h : 1;
  return true;
}

bool dump_summary(Summary* out) {
  if (!out) return false;
  // ponytail: the summary struct (about 400 bytes) lives in static storage so a 32 KB app stack is untouched.
  static esp_core_dump_summary_t sum;
  memset(&sum, 0, sizeof sum);
  if (esp_core_dump_get_summary(&sum) != ESP_OK) return false;
  memset(out, 0, sizeof *out);
  if (esp_core_dump_get_panic_reason(out->reason, sizeof out->reason) != ESP_OK) out->reason[0] = 0;
  memcpy(out->task, sum.exc_task, sizeof sum.exc_task);
  out->task[sizeof sum.exc_task] = 0;
  out->pc = sum.exc_pc;
  out->cause = sum.ex_info.exc_cause;
  out->vaddr = sum.ex_info.exc_vaddr;
  out->depth = (uint8_t)(sum.exc_bt_info.depth > 16 ? 16 : sum.exc_bt_info.depth);
  out->bt_corrupt = sum.exc_bt_info.corrupted;
  for (int i = 0; i < out->depth; i++) out->bt[i] = sum.exc_bt_info.bt[i];
  const size_t sl = sizeof sum.app_elf_sha256 < sizeof out->elf_sha - 1 ? sizeof sum.app_elf_sha256 : sizeof out->elf_sha - 1;
  memcpy(out->elf_sha, sum.app_elf_sha256, sl);  // hex digits as text (the IDF keeps the first few)
  out->elf_sha[sl] = 0;
  return true;
}

}  // namespace sys::crash
