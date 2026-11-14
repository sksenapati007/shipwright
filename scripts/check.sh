#!/usr/bin/env bash
# Shipwright phase-gate runner.   scripts/check.sh [firmware|tools|drydock|dock|harbor|all]
# Components that do not exist yet are skipped with a message, not failed. Host-only; bash 3.2 / macOS safe.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(dirname "$HERE")"
cd "$ROOT" || exit 2
if [ -x "$ROOT/.venv/bin/python" ]; then
  export PATH="$ROOT/.venv/bin:$PATH"
fi
PY=python
command -v python >/dev/null 2>&1 || PY=python3

FAILED=""
STEPS=0
step() { # step <label> <cmd...>
  local label="$1"; shift
  STEPS=$((STEPS + 1))
  echo "== $label"
  if "$@"; then echo "-- ok: $label"; else echo "-- FAILED: $label"; FAILED="$FAILED
  $label"; fi
}
skip() { echo "-- skipped: $1"; }

portability_grep() {
  # Portable code (everything under firmware/src except hal/esp32 and main.cpp, plus firmware/test)
  # must not include Arduino/ESP-IDF/FreeRTOS/SdFat/NimBLE or FreeInk SDK hardware headers (plan 2.1, 2.4).
  # PORT_ROOT overrides the tree (used by the self-test).
  local pat='^[[:space:]]*#[[:space:]]*include[[:space:]]*[<"](Arduino\.h|esp_[A-Za-z0-9_/]*\.h|freertos/|driver/|soc/|hal/gpio|SdFat|SPI\.h|Wire\.h|WiFi|HTTPClient|NimBLE|BLE[A-Za-z]*\.h|nvs[A-Za-z_]*\.h|sdkconfig\.h|lwip/|(BoardConfig|EInkDisplay|FreeInkDisplay|InputManager|SDCardManager|BatteryMonitor|Rtc|Usb''MassStorage|PowerManager|XteinkDetect)\.h)'
  local hits
  hits="$(cd "${PORT_ROOT:-.}" && grep -rEn --include='*.h' --include='*.hpp' --include='*.cpp' --include='*.c' --include='*.cc' -e "$pat" \
            firmware/src firmware/test 2>/dev/null \
          | grep -v '^firmware/src/hal/esp32/' | grep -v '^firmware/src/main\.cpp:' || true)"
  if [ -n "$hits" ]; then
    echo "portability: device-only includes in portable code:"
    printf '%s\n' "$hits" | sed 's/^/    /'
    return 1
  fi
  return 0
}

portability_self_test() {
  local t h rc=0
  t="$(mktemp -d "${TMPDIR:-/tmp}/swport.XXXXXX")"
  mkdir -p "$t/firmware/src/ui" "$t/firmware/src/hal/esp32" "$t/firmware/test"
  echo '#include <vector>' > "$t/firmware/src/ui/ok.cpp"
  echo '#include <BoardConfig.h>' > "$t/firmware/src/hal/esp32/ok.cpp"
  if ! PORT_ROOT="$t" portability_grep >/dev/null; then echo "  MISS: clean tree failed"; rc=1; fi
  for h in BoardConfig EInkDisplay FreeInkDisplay InputManager SDCardManager BatteryMonitor Rtc Usb''MassStorage PowerManager XteinkDetect; do
    echo "#include <$h.h>" > "$t/firmware/src/ui/x.cpp"
    if PORT_ROOT="$t" portability_grep >/dev/null; then echo "  MISS: $h.h not caught"; rc=1; fi
  done
  rm -rf "$t"
  [ "$rc" -eq 0 ] && echo "  portability self-test: ok"
  return "$rc"
}

serial_nonblocking() {
  # Session 1 (14 Nov 2026): a blocking USB-CDC log held the loop task past the task watchdog when a USB host was
  # attached but did not read the port, so the self-test never confirmed the image. setup() must set a 0 ms timeout.
  grep -Eq '^[[:space:]]*Serial\.setTxTimeoutMs\(0\);' firmware/src/main.cpp || { echo "main.cpp: Serial.setTxTimeoutMs(0) missing"; return 1; }
}

run_firmware() {
  if [ ! -f firmware/platformio.ini ]; then skip "firmware (no firmware/platformio.ini)"; return; fi
  step "pio run x4c" pio run -d firmware -e x4c
  step "gen_icons check" "$PY" scripts/gen_icons.py --check
  step "size_gate (image + static RAM)" "$PY" scripts/size_gate.py firmware/.pio/build/x4c/firmware.bin
  step "size_gate self-test (image + static RAM)" "$PY" scripts/size_gate.py --self-test
  step "pio test native" pio test -d firmware -e native
  step "pio run sim" pio run -d firmware -e sim
  step "sdkconfig_facts self-test" "$PY" scripts/sdkconfig_facts.py --self-test
  step "safety_gate" scripts/safety_gate.sh
  step "safety_gate self-test" scripts/safety_gate.sh --self-test
  step "portability grep" portability_grep
  step "portability grep self-test" portability_self_test
  step "serial log never blocks" serial_nonblocking
}

run_tools() {
  if [ ! -d tools/tests ]; then skip "tools (no tools/tests yet)"; return; fi
  step "pytest tools" "$PY" -m pytest tools/tests -q
}
run_drydock() {
  if [ ! -d drydock/tests ]; then skip "drydock (no drydock/tests yet)"; return; fi
  step "pytest drydock" "$PY" -m pytest drydock/tests -q
}
run_dock() {
  if [ ! -d dock/tests ]; then skip "dock (no dock/tests yet)"; return; fi
  step "pytest dock" "$PY" -m pytest dock/tests -q
}
run_harbor() {
  if [ ! -f harbor/package.json ]; then skip "harbor (no harbor/package.json yet)"; return; fi
  step "harbor typecheck" npm --prefix harbor run typecheck
  # The contract test (harbor/tests/contract.test.ts) drives the real C++ sync server through the sim binary,
  # so build it first; CONTRACT_REQUIRED=1 makes a missing binary a failure instead of a skip.
  step "pio run sim (for harbor contract test)" pio run -d firmware -e sim
  step "harbor test (incl. contract)" env CONTRACT_REQUIRED=1 npm --prefix harbor test
  step "harbor e2e" npm --prefix harbor run e2e
}

WHAT="${1:-all}"
case "$WHAT" in
  firmware) run_firmware ;;
  tools)    run_tools ;;
  drydock)  run_drydock ;;
  dock)     run_dock ;;
  harbor)   run_harbor ;;
  all)      run_firmware; run_tools; run_drydock; run_dock; run_harbor ;;
  *) echo "usage: $0 [firmware|tools|drydock|dock|harbor|all]"; exit 2 ;;
esac

if [ -n "$FAILED" ]; then
  echo "check.sh $WHAT: FAILED:$FAILED"
  exit 1
fi
echo "check.sh $WHAT: ok ($STEPS step(s))"
