#include "sys/crash.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "hal/clock.h"
#include "hal/fs.h"
#include "hal/kv.h"
#include "sys/cardcheck.h"
#include "sys/fsutil.h"
#include "sys/timeutil.h"
#include "version.h"

namespace sys {
namespace crash {
namespace {

constexpr const char* kNs = "sw";
constexpr const char* kKey = "crash_id";

bool plain_name(const char* n) {
  if (!n || !n[0] || strlen(n) >= kNameCap) return false;
  for (const char* p = n; *p; p++) {
    const char c = *p;
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '.')) return false;
  }
  const size_t l = strlen(n);
  return l > 4 && !strcmp(n + l - 4, ".txt");
}

struct ListCtx {
  char (*names)[kNameCap];
  int n, cap;
};
// Collects names, keeping the array sorted descending (newest first); the array holds the newest `cap`.
bool collect(void* c, const hal::fs::Ent& e) {
  ListCtx* l = (ListCtx*)c;
  if (e.dir || !plain_name(e.name)) return true;
  int pos = 0;
  while (pos < l->n && strcmp(l->names[pos], e.name) > 0) pos++;
  if (pos >= l->cap) return true;
  const int last = l->n < l->cap ? l->n : l->cap - 1;
  for (int i = last; i > pos; i--) memcpy(l->names[i], l->names[i - 1], kNameCap);
  snprintf(l->names[pos], kNameCap, "%s", e.name);
  if (l->n < l->cap) l->n++;
  return true;
}

void prune() {
  static char names[kKeep + 8][kNameCap];
  ListCtx l{names, 0, kKeep + 8};
  hal::fs::list(kDir, collect, &l);
  for (int i = kKeep; i < l.n; i++) {
    char p[96];
    snprintf(p, sizeof p, "%s/%s", kDir, names[i]);
    hal::fs::remove(p);
  }
}

}  // namespace

size_t format_report(const Summary& s, const char* version, const char* when, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  size_t n = 0;
  char line[160];
  auto put = [&](const char* text) {
    const size_t l = strlen(text);
    const size_t room = cap - 1 - n;
    const size_t k = l < room ? l : room;
    memcpy(out + n, text, k);
    n += k;
    out[n] = 0;
  };
  put("Shipwright crash report\n");
  snprintf(line, sizeof line, "firmware: %s\n", version ? version : "?");
  put(line);
  snprintf(line, sizeof line, "reported: %s (at the first boot after the crash)\n", when ? when : "unknown");
  put(line);
  snprintf(line, sizeof line, "reason: %s\n", s.reason[0] ? s.reason : "unknown");
  put(line);
  snprintf(line, sizeof line, "task: %s\n", s.task[0] ? s.task : "unknown");
  put(line);
  snprintf(line, sizeof line, "pc: 0x%08" PRIx32 "\n", s.pc);
  put(line);
  snprintf(line, sizeof line, "cause: %" PRIu32 "  vaddr: 0x%08" PRIx32 "\n", s.cause, s.vaddr);
  put(line);
  put("backtrace:");
  const int depth = s.depth > 16 ? 16 : s.depth;
  for (int i = 0; i < depth; i++) {
    snprintf(line, sizeof line, " 0x%08" PRIx32, s.bt[i]);
    put(line);
  }
  if (depth == 0) put(" (none)");
  if (s.bt_corrupt) put(" (corrupt)");
  put("\n");
  if (s.elf_sha[0]) {
    snprintf(line, sizeof line, "image: %s\n", s.elf_sha);
    put(line);
  }
  return n;
}

bool report_if_new(char* name_out, size_t cap) {
  if (name_out && cap) name_out[0] = 0;
  uint64_t id = 0;
  if (!dump_present(&id) || id == 0) return false;
  char want[24], have[24];
  snprintf(want, sizeof want, "%016" PRIx64, id);
  if (hal::kv::get(kNs, kKey, have, sizeof have) && !strcmp(have, want)) return false;  // already reported
  if (!hal::fs::mounted()) return false;
  if (!cardcheck::has_room(16 * 1024)) return false;
  Summary s;
  memset(&s, 0, sizeof s);
  if (!dump_summary(&s)) {
    snprintf(s.reason, sizeof s.reason, "dump present, summary unreadable");
  }
  char when[40] = "time unknown (clock not set)";
  char name[kNameCap];
  if (hal::clock::rtc_ok()) {
    const timeutil::Civil c = timeutil::civil_from_unix(hal::clock::now());
    snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d:%02d UTC", c.year, c.month, c.day, c.hour, c.minute, c.second);
    snprintf(name, sizeof name, "%04d%02d%02d-%02d%02d%02d.txt", c.year, c.month, c.day, c.hour, c.minute, c.second);
  } else {
    snprintf(name, sizeof name, "00000000-%08" PRIx32 ".txt", (uint32_t)(id ^ (id >> 32)));
  }
  char path[96];
  snprintf(path, sizeof path, "%s/%s", kDir, name);
  if (hal::fs::exists(path)) {  // two crashes within one second: keep both
    const size_t base = strlen(name) - 4;
    snprintf(name + base, sizeof name - base, "-%04x.txt", (unsigned)(id & 0xFFFF));
    snprintf(path, sizeof path, "%s/%s", kDir, name);
  }
  static char text[1024];
  const size_t n = format_report(s, version::VERSION, when, text, sizeof text);
  if (!fsutil::write_atomic(path, text, n)) return false;
  hal::kv::set(kNs, kKey, want);  // only after the file is safely written
  prune();
  if (name_out && cap) snprintf(name_out, cap, "%s", name);
  return true;
}

int list_reports(char names[][kNameCap], int max) {
  if (!names || max <= 0 || !hal::fs::mounted()) return 0;
  ListCtx l{names, 0, max};
  if (hal::fs::list(kDir, collect, &l) < 0) return 0;
  return l.n;
}

bool read_report(const char* name, char* out, size_t cap) {
  if (!plain_name(name) || !out || cap < 2) return false;
  char path[96];
  snprintf(path, sizeof path, "%s/%s", kDir, name);
  hal::fs::File* f = hal::fs::open(path, "r");
  if (!f) return false;
  const size_t n = hal::fs::read(f, out, cap - 1);
  hal::fs::close(f);
  out[n] = 0;
  return true;
}

bool report_headline(const char* name, char* out, size_t cap) {
  char text[400];
  if (!read_report(name, text, sizeof text)) return false;
  char reason[80] = "?", pc[24] = "?";
  const char* r = strstr(text, "reason: ");
  if (r) {
    r += 8;
    size_t k = strcspn(r, "\n");
    if (k >= sizeof reason) k = sizeof reason - 1;
    memcpy(reason, r, k);
    reason[k] = 0;
  }
  const char* p = strstr(text, "pc: ");
  if (p) {
    p += 4;
    size_t k = strcspn(p, " \n");
    if (k >= sizeof pc) k = sizeof pc - 1;
    memcpy(pc, p, k);
    pc[k] = 0;
  }
  snprintf(out, cap, "%s  pc %s", reason, pc);
  return true;
}

}  // namespace crash
}  // namespace sys
