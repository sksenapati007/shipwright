// Drydock simulator entry point (host only). Phase 0: parses the host HAL flags and proves the build.
// Later phases run the real screen loop here (single source of truth with the device firmware).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hal/host/hooks.h"
#include "version.h"

static int usage() {
  fprintf(stderr,
          "usage: sim [--sd DIR] [--time UNIX] [--fixtures FILE] [--live] [--kv FILE] [--kv-limit N] [--ota-dir DIR]\n");
  return 2;
}

int main(int argc, char** argv) {
  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    bool has_val = i + 1 < argc;
    if (!strcmp(a, "--sd") && has_val) {
      hal::host::fs_set_root(argv[++i]);
    } else if (!strcmp(a, "--time") && has_val) {
      hal::clock::set(strtoll(argv[++i], nullptr, 10));
    } else if (!strcmp(a, "--fixtures") && has_val) {
      if (!hal::host::net_load_fixtures(argv[++i])) {
        fprintf(stderr, "sim: cannot load fixtures %s\n", argv[i]);
        return 1;
      }
    } else if (!strcmp(a, "--live")) {
      hal::host::net_set_live(true);
    } else if (!strcmp(a, "--kv") && has_val) {
      hal::host::kv_set_file(argv[++i]);
    } else if (!strcmp(a, "--kv-limit") && has_val) {
      hal::host::kv_set_limit(atoi(argv[++i]));
    } else if (!strcmp(a, "--ota-dir") && has_val) {
      hal::host::ota_set_dir(argv[++i]);
    } else {
      return usage();
    }
  }
  hal::fs::mount();
  printf("shipwright sim %s (%s) time=%lld sd=%s\n", version::VERSION, version::BOARD_TAG,
         (long long)hal::clock::now(), hal::fs::mounted() ? "mounted" : "none");
  return 0;
}
