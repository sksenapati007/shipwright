#include "sys/perf.h"

namespace sys::perf {
namespace {
int g_depth = 0;
uint32_t g_outer = 0, g_total = 0;
void (*g_backend)(int) = nullptr;
int g_applied = 0;

void apply() {
  const int want = g_depth > 0 ? kBoostMhz : kBaseMhz;
  if (g_backend && want != g_applied) {
    g_backend(want);
    g_applied = want;
  }
}
}  // namespace

Boost::Boost() {
  g_total++;
  if (g_depth++ == 0) g_outer++;
  apply();
}
Boost::~Boost() {
  if (g_depth > 0) g_depth--;
  apply();
}

int depth() { return g_depth; }
uint32_t boosts_started() { return g_outer; }
uint32_t total_started() { return g_total; }
int mhz() { return g_depth > 0 ? kBoostMhz : kBaseMhz; }

void set_backend(void (*set_mhz)(int)) {
  g_backend = set_mhz;
  g_applied = 0;
  apply();
}
void reset() {
  g_depth = 0;
  g_outer = g_total = 0;
  g_backend = nullptr;
  g_applied = 0;
}

}  // namespace sys::perf
