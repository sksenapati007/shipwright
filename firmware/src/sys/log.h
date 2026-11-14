// Rolling log at /log.txt (plan 2.9: 256 KB). Header-only; never fails the caller.
#pragma once
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hal/clock.h"
#include "hal/fs.h"
#include "sys/fsutil.h"

namespace sys {

constexpr uint32_t LOG_MAX_BYTES = 256 * 1024;
constexpr uint32_t LOG_KEEP_BYTES = 128 * 1024;

// Optional live copy of every log line (the device sets it to the serial log; tests may set their own).
using LogSink = void (*)(const char* line);
inline LogSink& log_sink() {
  static LogSink s = nullptr;
  return s;
}

inline void log_line(const char* fmt, ...) {
  char msg[200];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  if (log_sink()) log_sink()(msg);
  if (!hal::fs::mounted()) return;
  char line[240];
  snprintf(line, sizeof line, "%lu %s\n", (unsigned long)hal::clock::millis(), msg);
  hal::fs::File* f = hal::fs::open("/log.txt", "a");
  if (!f) return;
  hal::fs::write(f, line, strlen(line));
  uint32_t sz = hal::fs::size(f);
  hal::fs::close(f);
  if (sz > LOG_MAX_BYTES) {
    // ponytail: roll by rewriting the newest 128 KB, upgrade to two rotating files if the copy stalls the UI.
    std::string all;
    if (fsutil::read_file("/log.txt", all, LOG_MAX_BYTES + 1024)) {
      size_t from = all.size() > LOG_KEEP_BYTES ? all.size() - LOG_KEEP_BYTES : 0;
      size_t nl = all.find('\n', from);
      if (nl != std::string::npos && from) from = nl + 1;
      fsutil::write_atomic("/log.txt", all.data() + from, all.size() - from);
    }
  }
}

}  // namespace sys

#define SW_LOG(...) ::sys::log_line(__VA_ARGS__)
